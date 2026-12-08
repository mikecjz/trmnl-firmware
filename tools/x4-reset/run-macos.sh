#!/usr/bin/env bash
# Run the x4-reset Docker image on macOS.
#
# Docker Desktop on macOS cannot pass /dev/cu.* USB serial ports into a
# container. This script bridges the port over the network instead:
#   1. finds the X4 by USB VID:PID 303a:1001 (not by usbmodem number),
#   2. starts esptool's RFC2217 server (esp_rfc2217_server) on the Mac,
#   3. runs the container against rfc2217://host.docker.internal:<port>,
#   4. stops the server when the container exits, and retries if the X4 went
#      back to sleep before the container reached it.
#
# All x4-reset arguments are passed through, e.g.:
#   ./run-macos.sh --dry-run
#   ./run-macos.sh            # erase only if the device looks stuck
#   ./run-macos.sh --force    # erase regardless
#
# Environment:
#   X4_IMAGE        image to run (default x4-reset)
#   X4_BACKUP_DIR   host directory for backups (default ./x4-backups)
#   X4_BRIDGE_PORT  TCP port for the bridge (default 4000)
#   X4_WAIT         seconds to wait for the device (default 120)
#   X4_VENV         venv holding the host-side esptool (default ~/.cache/x4-reset/venv)
#   PYTHON          python >= 3.10 used to create that venv
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
IMAGE="${X4_IMAGE:-x4-reset}"
BACKUP_DIR="${X4_BACKUP_DIR:-$PWD/x4-backups}"
BRIDGE_PORT="${X4_BRIDGE_PORT:-4000}"
WAIT="${X4_WAIT:-120}"
VENV="${X4_VENV:-$HOME/.cache/x4-reset/venv}"
ESPTOOL_VERSION="5.1.0"   # keep in step with the Dockerfile

say() { echo "[run-macos] $*"; }
die() { echo "[run-macos] ERROR: $*" >&2; exit 1; }

command -v docker >/dev/null || die "docker not found; install Docker Desktop"
docker info >/dev/null 2>&1 || die "Docker is not running; start Docker Desktop"
docker image inspect "$IMAGE" >/dev/null 2>&1 || die "image $IMAGE not found; build it: docker build -t $IMAGE $HERE"

# --- host-side esptool (only its RFC2217 server and pyserial are used) ------
if [ ! -x "$VENV/bin/esp_rfc2217_server" ]; then
  PY="${PYTHON:-}"
  if [ -z "$PY" ]; then
    for c in python3.13 python3.12 python3.11 python3.10 python3; do
      if command -v "$c" >/dev/null && "$c" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; then
        PY="$(command -v "$c")"; break
      fi
    done
  fi
  [ -n "$PY" ] || die "need Python >= 3.10 on the host for the USB bridge (brew install python), or set PYTHON"
  say "creating $VENV with esptool==$ESPTOOL_VERSION (one-time)"
  "$PY" -m venv "$VENV"
  "$VENV/bin/pip" install -q "esptool==$ESPTOOL_VERSION"
fi

# --- find the device by VID:PID ---------------------------------------------
find_port() {
  "$VENV/bin/python" - <<'EOF'
from serial.tools import list_ports
ports = [p.device for p in list_ports.comports() if p.vid == 0x303A and p.pid == 0x1001]
print("\n".join(ports))
EOF
}

# The esptool reset sequence for the ESP32-S3 USB-Serial/JTAG port; the server's
# default is the one for USB-UART bridges.
TMPD="$(mktemp -d -t x4-reset)"
CFG="$TMPD/esptool.cfg"
cat > "$CFG" <<'EOF2'
[esptool]
custom_reset_sequence = R0|D0|W0.1|D1|R0|W0.1|R1|D0|R1|W0.1|D0|R0
EOF2
LOG="$TMPD/bridge.log"
BRIDGE_PID=""
stop_bridge() {
  [ -n "$BRIDGE_PID" ] && { kill "$BRIDGE_PID" 2>/dev/null || true; wait "$BRIDGE_PID" 2>/dev/null || true; }
  BRIDGE_PID=""
}
trap 'stop_bridge; rm -f "$CFG"' EXIT INT TERM   # the bridge log is kept for debugging
mkdir -p "$BACKUP_DIR"

DEADLINE=$(( $(date +%s) + WAIT ))
ATTEMPT=0
while :; do
  ATTEMPT=$((ATTEMPT + 1))
  # --- find the device by VID:PID --------------------------------------------
  say "looking for the X4 (USB 303a:1001); press a bottom key to wake it if it is asleep ..."
  PORTS=""
  while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    PORTS="$(find_port)"
    [ -n "$PORTS" ] && break
    sleep 0.25
  done
  N="$(printf '%s' "$PORTS" | grep -c . || true)"
  [ "$N" -eq 0 ] && die "no USB device 303a:1001 found within ${WAIT}s. Wake the X4 with a bottom key, or use download mode (power off, hold UP while plugging in USB). Check the cable carries data."
  [ "$N" -gt 1 ] && die "more than one 303a:1001 device connected, unplug the others:
$PORTS"
  DEV="$PORTS"
  say "found X4 at $DEV (attempt $ATTEMPT)"

  # --- bridge ----------------------------------------------------------------
  # esp_rfc2217_server listens on all interfaces and has no authentication; bind
  # it to loopback only (Docker Desktop still reaches it via host.docker.internal).
  ESPTOOL_CFGFILE="$CFG" "$VENV/bin/python" -c '
import socket, sys
_bind = socket.socket.bind
socket.socket.bind = lambda s, a: _bind(s, ("127.0.0.1", a[1]) if isinstance(a, tuple) and a[0] == "" else a)
sys.argv = ["esp_rfc2217_server"] + sys.argv[1:]
from esp_rfc2217_server import main
main()
' -p "$BRIDGE_PORT" "$DEV" >"$LOG" 2>&1 &
  BRIDGE_PID=$!
  for _ in $(seq 1 40); do
    nc -z 127.0.0.1 "$BRIDGE_PORT" 2>/dev/null && break
    kill -0 "$BRIDGE_PID" 2>/dev/null || break
    sleep 0.1
  done
  if ! kill -0 "$BRIDGE_PID" 2>/dev/null; then
    say "bridge could not open $DEV (device went back to sleep?), retrying"
    BRIDGE_PID=""; sleep 1; continue
  fi
  say "RFC2217 bridge on 127.0.0.1:$BRIDGE_PORT -> $DEV (log: $LOG)"

  set +e
  docker run --rm \
    -v "$BACKUP_DIR:/backup" \
    "$IMAGE" --port "rfc2217://host.docker.internal:${BRIDGE_PORT}?ign_set_control" "$@"
  RC=$?
  set -e
  stop_bridge
  # 4 = could not connect: the X4 fell asleep before the container reached it.
  if [ "$RC" -eq 4 ] && [ "$(date +%s)" -lt "$DEADLINE" ]; then
    say "the X4 went back to sleep before it could be reached; waiting for it again"
    sleep 1; continue
  fi
  break
done
say "backups are in $BACKUP_DIR"
exit "$RC"
