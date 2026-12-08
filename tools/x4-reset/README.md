# x4-reset: get a stuck Xteink X4 Classic out of its setup loop

A Docker image that finds a connected X4 Classic over USB, backs up its
settings, checks whether it is stuck, and erases **only the settings (NVS)
region** (`0xE000`, size `0x5000`). The app firmware is not touched.

## What "stuck" means

The X4 loops between the loading screen and **"Wi-Fi connected, but
/api/setup returned an error"**. It has Wi-Fi saved but no API key, so it calls
`/api/setup` on every wake, and that call fails without an HTTP response. The
USB log shows `API key or friendly ID not saved`, then
`X4C: setup: outcome=3 sleep=0 errScreen=16`.

The tool detects this from the settings themselves. If the backup has Wi-Fi
networks saved but no `api_key`/`friendly_id` in the `data` namespace, the
device is stuck. That is the same check the firmware's `ensureDeviceSetUp()`
makes. The tool erases in that case. Otherwise it stops after the backup,
unless you pass `--force`.

| Diagnosis | Meaning | Erases? |
|---|---|---|
| `STUCK` | Wi-Fi saved, no API key: retries `/api/setup` every wake | yes |
| `OK` | API key saved: device is set up | only with `--force` |
| `UNSET` / `EMPTY` | nothing saved: device should already show the setup portal | only with `--force` |

What it does, in one USB session:

1. Finds the device by USB VID:PID **`303a:1001`**, not by `usbmodem` number. It
   fails if it finds none, or more than one.
2. Connects to the ESP32-S3 ROM loader (`--no-stub`, the only mode that is
   reliable on this unit) and checks the chip is an ESP32-S3.
3. Reads the partition table and refuses to continue unless `nvs` is at
   `0xE000` with size `0x5000`.
4. Writes `x4c-nvs-backup-YYYYMMDD-HHMMSS.bin` to the mounted backup directory
   and reads it back. **If the backup fails, nothing is erased.**
5. Diagnoses the backup (table above).
6. If it is erasing, runs `erase-region 0xE000 0x5000` and checks the region
   reads blank. Then it restarts the device.

esptool is pinned in the image (`esptool==5.1.0`, the 5.1 line the firmware
is flashed with).

## Build

```sh
cd tools/x4-reset
docker build -t x4-reset .
```

## Run on macOS

Docker Desktop on macOS **cannot pass USB serial devices (`/dev/cu.*`) into a
container**. `run-macos.sh` bridges the port over the network instead:

1. It finds the X4 by `303a:1001` on the Mac.
2. It starts esptool's RFC2217 server (`esp_rfc2217_server`) on the Mac,
   listening on `127.0.0.1` only.
3. It runs the container with `--port rfc2217://host.docker.internal:4000`.
4. It stops the server when the container exits.

The first run creates `~/.cache/x4-reset/venv` containing `esptool==5.1.0`.
This needs Python 3.10 or newer on the Mac (`brew install python`). The
container still does all the work; the host only runs the serial bridge.

```sh
cd tools/x4-reset
./run-macos.sh --dry-run    # back up + diagnose, never erase
./run-macos.sh              # back up, erase only if the device is stuck
./run-macos.sh --force      # back up, erase regardless
```

Backups go to `./x4-backups/` in the current directory, or set
`X4_BACKUP_DIR=/some/dir`. Other settings: `X4_BRIDGE_PORT` (default `4000`)
and `X4_WAIT`, the number of seconds to wait for the device (default `120`).

A run takes about **2 minutes**: reading 20 KB through the ROM loader over the
bridge runs at about 1.6 kbit/s. Keep the device plugged in until it says
`device restarted`.

Exit codes: `0` done (or dry run), `3` not stuck so nothing erased, `1` error.

## Run on Linux

The container can open the USB port itself, so no bridge is needed. Give it
`/dev` so it can find the device by VID:PID:

```sh
mkdir -p x4-backups
docker run --rm --privileged -v /dev:/dev \
  -v "$PWD/x4-backups:/backup" x4-reset --dry-run    # or no flag / --force
```

Without `--privileged`, allow only USB serial devices
(`ttyACM*` is character major 166):

```sh
docker run --rm --device-cgroup-rule='c 166:* rmw' -v /dev:/dev \
  -v "$PWD/x4-backups:/backup" x4-reset
```

If you already know the port, `--device /dev/ttyACM0 ... x4-reset --port /dev/ttyACM0` also works.
Your user may need to be in the `dialout` group (or `uucp` on Arch) for the
host to see the port at all.

## What to do with the device

The X4's USB port **only exists while it is awake**. It disappears when the
device goes into deep sleep between refreshes. Pick one:

- **Wake it:** press one of the bottom keys, then start the tool. The tool
  waits up to 120 s for the device to appear. A stuck X4 also wakes on its own
  timer, and the tool catches that too. Once connected, the tool holds it in
  the ROM loader, so it cannot go back to sleep mid-run.
- **Download mode** (most reliable, use it if waking doesn't work): power the
  device fully off, hold **UP** (the side key) while plugging in USB, and keep
  holding for about 2 s after it connects. The device stays in the ROM loader
  until it is reset. The screen does not change.

Use a USB **data** cable plugged straight into the computer. Charge-only
cables are the most common reason nothing is found.

### After the wipe

The tool restarts the device. It boots with no settings and shows the
**`TRMNL-xxxxxx` setup portal** screen:

1. Join the `TRMNL-xxxxxx` Wi-Fi network from your phone or laptop.
2. In the portal, choose your Wi-Fi and enter the server URL (use one the
   device can actually reach; an unreachable server is what caused the loop).
3. Save. The device connects, calls `/api/setup`, stores its new API key and
   shows its screen. The server-side registration is keyed by MAC, so the
   device re-registers without any change on the server.

If the screen doesn't change after the wipe, unplug and replug USB, or press
the power key.

## Restore the previous settings

The backup is a byte-for-byte copy of the settings region. To put it back
(for example, after a `--force` wipe you didn't need), with the device awake
or in download mode:

```sh
# macOS: the port name varies, check with: ls /dev/cu.usbmodem*
# Linux: usually /dev/ttyACM0
esptool --chip esp32s3 --port <port> --no-stub \
  write-flash 0xE000 x4-backups/x4c-nvs-backup-YYYYMMDD-HHMMSS.bin
```

On macOS you can use the esptool the tool installed:
`~/.cache/x4-reset/venv/bin/esptool`. On Linux you can run the image:

```sh
docker run --rm --privileged -v /dev:/dev -v "$PWD/x4-backups:/backup" \
  --entrypoint esptool x4-reset --chip esp32s3 --port /dev/ttyACM0 --no-stub \
  write-flash 0xE000 /backup/x4c-nvs-backup-YYYYMMDD-HHMMSS.bin
```

Restoring a stuck device's backup puts it back in the loop. Restore only a
backup taken while the device was working.

## Notes

- The backup contains your saved Wi-Fi passwords and the device API key.
  Keep it private.
- The tool doesn't read the USB log. The X4 flushes its log and goes back to
  sleep within seconds, and the port vanishes with it. Reading the settings
  directly gives the same answer every time, whatever the timing.
- The RFC2217 bridge has no authentication. `run-macos.sh` binds it to
  `127.0.0.1` and stops it when the run ends.
- See `docs/xteink-x4c-recovery.md` for full-flash backup and reflashing.
