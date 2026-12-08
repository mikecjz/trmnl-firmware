#!/usr/bin/env python3
"""Detect a connected Xteink X4 Classic and reset its settings (NVS) region.

Steps:
  1. Find the device by USB VID:PID 303a:1001, or use --port
     (a local device path or an rfc2217:// URL from esp_rfc2217_server).
  2. Check the partition table: nvs must be at 0xE000, size 0x5000.
  3. Back up the NVS region to a timestamped file. Abort if that fails.
  4. Check whether the device is stuck, from the backup: Wi-Fi saved but no
     API key or friendly ID in the "data" namespace. That is the condition
     that makes ensureDeviceSetUp() call /api/setup on every wake (log line
     "API key or friendly ID not saved", then "errScreen=16" when it fails).
  5. Erase 0xE000..0x13000 only if it is stuck or --force is given,
     and --dry-run is not set. The app firmware is never touched.
"""

import argparse
import datetime
import hashlib
import os
import struct
import sys
import time

VID, PID = 0x303A, 0x1001
NVS_OFFSET, NVS_SIZE = 0xE000, 0x5000
PTABLE_OFFSET, PTABLE_SIZE = 0x8000, 0x400  # first 32 entries
CHIP = "esp32s3"


def log(msg):
    print(f"[x4-reset] {msg}", flush=True)


def die(msg, code=1):
    print(f"[x4-reset] ERROR: {msg}", file=sys.stderr, flush=True)
    sys.exit(code)


# --------------------------------------------------------------------------
# Port discovery
# --------------------------------------------------------------------------

def find_ports():
    from serial.tools import list_ports

    return [p for p in list_ports.comports() if p.vid == VID and p.pid == PID]


def resolve_port(args):
    if args.port:
        return args.port
    deadline = time.time() + args.wait
    hinted = False
    while True:
        ports = find_ports()
        if len(ports) == 1:
            p = ports[0]
            log(f"found X4 at {p.device} ({p.description}, serial {p.serial_number})")
            return p.device
        if len(ports) > 1:
            listing = "\n".join(f"  {p.device}  {p.description}  serial={p.serial_number}" for p in ports)
            die(f"more than one {VID:04x}:{PID:04x} device connected; unplug the others "
                f"or pass --port:\n{listing}")
        if time.time() >= deadline:
            die(f"no USB device with VID:PID {VID:04x}:{PID:04x} found.\n"
                "  - Wake the X4 with a bottom key (the USB port only exists while it is awake), or\n"
                "  - put it in download mode: power off, hold UP while plugging in USB.\n"
                "  - Use a data cable, not a charge-only one.\n"
                "  - In Docker on Linux, run with --privileged -v /dev:/dev (see README).\n"
                "  - On macOS, Docker cannot see USB: use run-macos.sh (see README).")
        if not hinted:
            log(f"waiting up to {args.wait}s for {VID:04x}:{PID:04x}: press a bottom key on the X4 to wake it ...")
            hinted = True
        time.sleep(1)


# --------------------------------------------------------------------------
# esptool (one session: one connection, one reset into the ROM loader)
# --------------------------------------------------------------------------

def connect(port):
    from esptool.cmds import attach_flash, detect_chip

    log(f"connecting to {port} (ROM loader, --no-stub) ...")
    try:
        esp = detect_chip(port, connect_mode="default-reset")
    except Exception as exc:  # noqa: BLE001
        die(f"could not connect to the X4 on {port}: {exc}\n"
            "  The USB port disappears when the X4 goes back to sleep. Wake it with a bottom key\n"
            "  and run again, or use download mode (power off, hold UP while plugging in USB).", code=4)
    if esp.CHIP_NAME != "ESP32-S3":
        die(f"expected an ESP32-S3, found {esp.CHIP_NAME}; refusing to touch it")
    log(f"connected: {esp.get_chip_description()}, MAC {':'.join(f'{b:02x}' for b in esp.read_mac())}")
    attach_flash(esp)
    return esp


def read_region(esp, offset, size):
    from esptool.cmds import read_flash

    log(f"reading {size:#x} bytes at {offset:#x} ...")
    try:
        data = read_flash(esp, offset, size, None, no_progress=True)
    except Exception as exc:  # noqa: BLE001
        log(f"read failed: {exc}")
        return None
    return data if data is not None and len(data) == size else None


def finish(esp, mode="hard-reset"):
    from esptool.cmds import reset_chip

    try:
        reset_chip(esp, mode)
        log("device restarted")
    except Exception as exc:  # noqa: BLE001
        log(f"could not restart the device ({exc}); unplug and replug it")
    try:
        esp._port.close()
    except Exception:  # noqa: BLE001
        pass


# --------------------------------------------------------------------------
# Partition table / NVS parsing
# --------------------------------------------------------------------------

def find_nvs_partition(table):
    for i in range(0, len(table), 32):
        e = table[i:i + 32]
        if e[:2] != b"\xaa\x50":
            continue
        ptype, subtype, offset, size = struct.unpack_from("<BBII", e, 2)
        label = e[12:28].split(b"\0")[0].decode(errors="replace")
        if ptype == 0x01 and subtype == 0x02:
            return label, offset, size
    return None


def parse_nvs(blob):
    """Return {namespace: set(keys)} for written entries in an NVS image."""
    ns_names = {}
    entries = []
    for page_off in range(0, len(blob), 4096):
        page = blob[page_off:page_off + 4096]
        state = struct.unpack_from("<I", page, 0)[0]
        if state not in (0xFFFFFFFE, 0xFFFFFFFC):  # active or full
            continue
        bitmap = page[32:64]
        i = 0
        while i < 126:
            st = (bitmap[i // 4] >> ((i % 4) * 2)) & 0x3
            if st != 0x2:  # not "written"
                i += 1
                continue
            e = page[64 + i * 32:64 + (i + 1) * 32]
            ns, etype, span = e[0], e[1], max(e[2], 1)
            key = e[8:24].split(b"\0")[0].decode(errors="replace")
            if ns == 0:
                ns_names[e[24]] = key
            else:
                entries.append((ns, key))
            i += span
    result = {}
    for ns, key in entries:
        result.setdefault(ns_names.get(ns, f"#{ns}"), set()).add(key)
    return result


def diagnose(nvs):
    data = nvs.get("data", set())
    wifi = nvs.get("wificaptive", set())
    has_wifi = any(k.endswith("ssid") for k in wifi)
    has_key = "api_key" in data and "friendly_id" in data
    if not nvs:
        return "empty", "NVS is empty (device already reset; it should show the TRMNL-xxxxxx portal)"
    if has_key:
        return "ok", "API key and friendly ID are saved: device is set up, not stuck in /api/setup"
    if has_wifi:
        return "stuck", "Wi-Fi saved but no API key/friendly ID: device retries /api/setup on every wake"
    return "unset", "no Wi-Fi and no API key saved: device should be in its setup portal"


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default=os.environ.get("X4_PORT"),
                    help="serial port or rfc2217://host:port URL (default: search for 303a:1001; env X4_PORT)")
    ap.add_argument("--backup-dir", default=os.environ.get("X4_BACKUP_DIR", "/backup"),
                    help="where to write the NVS backup (default /backup, mount a host volume there)")
    ap.add_argument("--force", action="store_true", help="erase even if the device does not look stuck")
    ap.add_argument("--dry-run", action="store_true", help="back up and diagnose only; never erase")
    ap.add_argument("--wait", type=int, default=120, help="seconds to wait for the device to appear (default 120)")
    args = ap.parse_args()

    if not os.path.isdir(args.backup_dir):
        die(f"backup directory {args.backup_dir} does not exist; mount one with -v \"$PWD/backups:/backup\"")
    if not os.access(args.backup_dir, os.W_OK):
        die(f"backup directory {args.backup_dir} is not writable")

    port = resolve_port(args)

    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    esp = connect(port)

    # 1. Partition table sanity check (read-only).
    table = read_region(esp, PTABLE_OFFSET, PTABLE_SIZE)
    if table is None:
        finish(esp)
        die("could not read the partition table; nothing was erased")
    nvs_part = find_nvs_partition(table)
    if nvs_part is None:
        finish(esp)
        die("no nvs partition in the partition table; refusing to erase anything")
    label, off, size = nvs_part
    log(f"partition table: {label!r} at {off:#x}, size {size:#x}")
    if (off, size) != (NVS_OFFSET, NVS_SIZE):
        finish(esp)
        die(f"expected nvs at {NVS_OFFSET:#x}/{NVS_SIZE:#x}; this is not the TRMNL X4 layout, refusing to erase")

    # 2. Backup. Abort on any failure.
    backup_path = os.path.join(args.backup_dir, f"x4c-nvs-backup-{stamp}.bin")
    blob = read_region(esp, NVS_OFFSET, NVS_SIZE)
    if blob is None:
        finish(esp)
        die("backup failed; nothing was erased")
    try:
        with open(backup_path, "wb") as f:
            f.write(blob)
            f.flush()
            os.fsync(f.fileno())
        with open(backup_path, "rb") as f:
            if f.read() != blob:
                raise OSError("read-back mismatch")
    except OSError as exc:
        finish(esp)
        die(f"could not write the backup to {backup_path} ({exc}); nothing was erased")
    log(f"backup written: {backup_path} ({len(blob)} bytes, sha256 {hashlib.sha256(blob).hexdigest()[:16]}...)")

    # 3. Diagnose from the backup.
    nvs = parse_nvs(blob)
    for ns in sorted(nvs):
        log(f"nvs namespace {ns!r}: {len(nvs[ns])} keys")
    state, why = diagnose(nvs)
    log(f"diagnosis: {state.upper()} - {why}")

    if args.dry_run:
        log("dry run: not erasing.")
        finish(esp)
        return 0
    if state != "stuck" and not args.force:  # exit 3: not stuck
        log("device does not look stuck; not erasing (use --force to erase anyway).")
        finish(esp)
        return 3

    # 4. Erase the NVS region only, then reboot into the setup portal.
    from esptool.cmds import erase_region

    log(f"erasing {NVS_SIZE:#x} bytes at {NVS_OFFSET:#x} (settings only; app firmware untouched) ...")
    try:
        erase_region(esp, NVS_OFFSET, NVS_SIZE)
    except Exception as exc:  # noqa: BLE001
        finish(esp)
        die(f"erase failed ({exc}); backup is at {backup_path}")
    after = read_region(esp, NVS_OFFSET, 0x1000)
    if after is not None and after != b"\xff" * 0x1000:
        log("WARNING: first NVS page is not blank after the erase")
    finish(esp)
    log("settings erased. The X4 restarts into its TRMNL-xxxxxx setup portal.")
    log(f"to undo: esptool --chip {CHIP} --port <port> --no-stub write-flash {NVS_OFFSET:#x} {os.path.basename(backup_path)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
