# Xteink X4 Classic (X4 v2) — board notes for the TRMNL firmware

Provenance: this file captures what was extracted from the two existing X4C
implementations before writing any TRMNL board code.

* CrossPoint `x4c` (`crosspoint-reader/crosspoint-reader`, env `x4c`, PR #3279,
  merged 2026-08-29) and the `freeink-sdk` submodule it builds against:
  `freeink-sdk/docs/xteink-x4c-support.md` and the `XTEINK_X4_CLASSIC` board
  profile in `freeink-sdk/libs/hardware/BoardConfig/include/BoardConfig.h`.
* Papyrix `x4c` (`bigbag/papyrix-reader`, env `x4c`): the
  `kX4ClassicProfile` in `lib/BoardSupport/src/BoardProfiles.cpp`.

Both are MIT-licensed; this repo is GPLv3, so borrowing the data is compatible
with attribution (CrossPoint notes the pinout was reverse-engineered from the
stock X4C flash, app `xteink_app v7.0.11`, board tag `ESP32S3_X4_CLA`).

## Agreed hardware

| Item | Value |
|---|---|
| SoC | ESP32-S3, 16 MB flash, 8 MB PSRAM (N16R8) |
| Display | 800x480 1-bit SPI e-paper, 4.28" class |
| Panel controllers | SSD1677 / UC8179 / UC8279, varies per production unit |
| Display SPI | SCLK 12, MOSI 11 (write-only, no MISO), CS 13, DC 14, RST 10, BUSY 18 |
| Display rail | GPIO1 — master peripheral/panel rail, HIGH at boot |
| Buttons | 7 discrete active-low GPIOs (no ADC ladder, no touch) |
| Power button | GPIO3 |
| Side keys | GPIO0, GPIO7 (page turn) |
| Bottom keys | GPIO5 (left), GPIO2 (right), GPIO8 (confirm), GPIO9 (back) |
| Battery gauge | CW2017 at I2C 0x63 (shared bus SDA 39 / SCL 38 @ 400 kHz) |
| Charge status | GPIO21 `STAT`, active HIGH |
| RTC | BM8563 at I2C 0x51 |
| IMU | QMI8658 at I2C 0x6B |
| SD card | native SDMMC 1-bit: CLK 41, CMD 42, DAT0 40; power enable GPIO6 (active low) |
| USB | native ESP32-S3 USB-OTG, D- 19 / D+ 20 |

## What was changed in the TRMNL firmware

* `platformio.ini`: new `[env:xteink_x4_classic]` on `esp32s3_n16r8` with the
  pioarduino 55.03.37 platform and the 16 MB `boards/trmnl_x_partitions.csv`
  (dual OTA). It is the SPI/`bb_epaper` path (no `PARALLEL_EPD`, unlike
  `TRMNL_X`). It carries the same `board_build.embed_txtfiles` cert list as the
  other S3 SPI env (`seeed_sticky`); without it the IDF build graph generates a
  `https_server.crt.S` node with a doubled build path and fails in SCons. The
  env is fully standalone rather than `extends = env:esp32_base` for the same
  reason: the SPI S3 envs are the supported shape here.
* `.github/workflows/x4c-build.yml`: fork CI that builds both `TRMNL_X` (the
  stock S3 target) and `xteink_x4_classic` and uploads each env's
  `firmware.bin` / `bootloader.bin` / `partitions.bin` as artifacts.
* `src/board_config.cpp`: device row `xteink_x4_classic` with the SPI pins
  above, `interrupt_pin` 3 (power button), `BATT_NONE`, placeholder panel set.
* `src/sleep_session.cpp`: hold GPIO1 HIGH across deep sleep on top of the
  existing power-button (`interrupt_pin` = 3) wake. GPIO1 is treated as the
  board's power latch, matching Papyrix's `PowerConfig{1, true}` and CrossPoint's
  master rail.
* `src/x4c_panel.cpp` / `include/x4c_panel.h`: factory/`0x70`/default panel
  resolution, the three `dpList` entries, and the UC8179/UC8279 init tables.
* `src/battery/cw2017_battery.cpp`: read-only CW2017 gauge (I2C 0x63) with a
  last-good / nominal-3.9 V fallback; selected by `BATT_CW2017`.
* `src/power/x4c_stat_power.cpp`: GPIO21 charge STAT (active HIGH) into the
  existing `ChargingStatus` path.
* `include/config.h`: `X4C_SIDE_KEY_0_IS_UP`, the single side-key direction
  define; it still needs one physical press before it is trusted. Also the
  X4C button pin map and `X4C_REFRESH_KEY_MASK`, which selects the manual
  refresh button (see below).
* `docs/xteink-x4c-recovery.md`: ROM-loader recovery, full-flash backup and
  restore, merged/app-only flash offsets, back-to-stock.

## Panel resolution (implemented)

`src/x4c_panel.cpp` runs before `bb_epaper` takes the SPI bus and resolves the
controller with the reference implementations' precedence:

1. factory `hw_calib` / `screenType`: 1 or 0x0B -> UC8179, 2 or 0x0C -> UC8279,
   3 -> SSD1677;
2. the stock `0x70` VER read, clocked back half-duplex on MOSI, id 0x01/0x40 ->
   UC8179, 0x02/0x03/0x41/0x42/0x67/0x68/0x69 -> UC8279;
3. the documented default, UC8279 (every X4C field unit without `hw_calib` has
   reported an UltraChip part; SSD1677 units are expected to carry screenType 3).

The resolved controller selects a `dpList` entry: `EPD_X4C_SSD1677` uses
bb_epaper's proven EP426 SSD1677 profile (the C3 X4's panel family), while
`EPD_X4C_UC8179` and `EPD_X4C_UC8279` share bb_epaper's generic 800x480 UC81xx
base and load the X4C init tables from `src/x4c_panel.cpp` (ported from
Papyrix's `Uc8179X4ProDriver` / `Uc8279X4ProDriver`; the UC8279 table omits the
X4 Pro's PLL command, as the Classic does).

## Manual refresh button (implemented)

The X4 Classic has no OS and no touch panel: every button is a bare GPIO, so a
button action can only be defined in firmware. There is nothing bound at a
device or OS level to reuse.

| Button | GPIO | Behaviour |
|---|---|---|
| Bottom left / right / confirm / back | 5 / 2 / 8 / 9 | **Manual refresh**: wakes the unit, fetches `/api/display`, redraws with a forced full panel update |
| Power, tap | 3 | Wakes the unit: logo, fetch, redraw. Only read on a wake by this key |
| Power, double-press | 3 | Runs the server's special function. Only read on a wake by this key |
| Power, hold 1–5 s | 3 | **Manual refresh**, the same as the bottom keys; acts on release, asleep or awake |
| Power, hold 5–15 s | 3 | Opens the setup page. Saved Wi-Fi networks, the server URL and pairing are all kept; acts on release, asleep or awake |
| Power, hold 15 s | 3 | Wipes all settings and opens the setup page; acts at 15 s with the key still down, asleep or awake |
| Side up / side down | 0 / 7 | Wired and active low; not used by the dashboard |

How the manual refresh works:

1. `src/sleep_session.cpp` arms **ext1** on the RTC GPIO mask in
   `X4C_WAKE_KEY_MASK` (power + the four bottom keys) instead of ext0 on Power
   alone, so a bottom-key press wakes the chip. `src/pins.cpp` gives every wake
   key a pull-up.
   The pull-up must be the **RTC pad pull-up** (`rtc_gpio_pullup_en`), not just
   `pinMode(INPUT_PULLUP)`: the digital pull-up is lost with the digital domain
   in deep sleep, and these pins have no external pull-up. Without it the pins
   float low, ext1 fires the instant the chip sleeps and the unit boot-loops
   (wake logo, dashboard, sleep, immediate wake). Any key that still reads low at
   sleep time — held, stuck, or pressed by a stand — is left out of that sleep's
   ext1 mask for the same reason; if none are released the wake is timer-only.
   The five levels and the armed mask are logged as
   `X4C: sleep: keys p3=… p5=… p2=… p8=… p9=… mask=… draws=…`, where `draws` is
   the number of panel updates in that boot (partial and full together).
2. `src/button.cpp` reads `esp_sleep_get_ext1_wakeup_status()` to learn which key
   woke the unit; that works even for a tap released before boot reaches the
   read. A bottom-key-only wake does not read the Power key's taps. A
   `X4C: wake: reason=… mask=… prev_reason=… prev_mask=… prev_draws=…` line
   records the previous natural wake (and its draw count) in RTC memory, because
   opening the USB console resets the chip and loses the live wake cause. On a
   refresh-key wake `prev_draws=1` means the logo frame was skipped.
3. `src/wake_init.cpp` sets the `force_full_refresh` flag instead.
4. Because that flag is set before the boot's first draw, `src/bl.cpp` also skips
   `showWakeLogo()` on a refresh-key wake: the press goes straight to the fetch
   with the previous dashboard left on the panel, then one full refresh. Power
   and cold boots still show the logo.
5. `src/display_session.cpp` skips the "same filename as last wake, keep the
   screen" short-circuit, so the cached image is re-sent to the panel.
6. `src/display.cpp` forces `REFRESH_FULL` for that wake. The UC8279 path treats
   that as an unconditional OTP flash (`x4c_uc8279_full_update()`), bypassing the
   dirty-rect diff and the DU partial, and restarts the partial/ghosting counter
   (`iUpdateCount = 0`). This is the one button path that is deliberately a
   flash: bottom left / right / confirm / back (GPIO 5 / 2 / 8 / 9).
7. Presses while the unit is **awake** are caught too. ext1 only sees a key while
   the chip sleeps, and at a short refresh interval most of a cycle is awake time
   (boot, Wi-Fi, fetch, draw; the fetch grid takes that time out of the sleep).
   `src/x4c_refresh_keys.cpp` samples the four bottom keys every 10 ms, started
   first thing in `bl_init()` (debounced by `lib/trmnl` `key_press_latch`). A
   key that is already down then and comes up within 1 s was tapped during the
   boot window and counts too; the key that woke the chip, a deferred press's
   key, or a key held longer (stuck, held by a stand) does not. Where the press
   lands decides what serves it:
   - before the fetch starts: that fetch becomes the manual refresh;
   - during the fetch (after the download, before the draw): that draw becomes
     the full flash, since the image was just fetched (no second fetch);
   - during the draw: Wi-Fi is kept up through the draw on this board, so
     `bl.cpp` runs the manual fetch straight away on the open connection (at
     most 2 per wake);
   - as the unit goes to sleep: `arm_x4c_wake_keys()` records it in RTC memory
     and arms a 100 ms timer, so the next wake does the manual refresh.
   A press stays owed until a manual fetch for it succeeds. If it fails (Wi-Fi,
   server, an error path that sleeps), sleep entry retries it once on a 100 ms
   re-wake; a second failure is dropped so a dead server cannot loop.
   A deferred or key wake rejoins the last AP on its channel without a scan and
   reuses that join's DHCP lease (`src/wifi_network.cpp`, from PR #1 plus the
   lease). A failed manual fetch on a reused lease forgets it.
   The sampling task itself never logs: `esp_log_write()` needs more stack than
   the task has (newlib's vfprintf alone is an 800-byte frame), and an early
   build that logged from the task panic-reset on every awake press.

## Power key holds (implemented; not yet tested on hardware)

`src/x4c_power_key.cpp`, with the timing in `lib/trmnl` `key_hold` (native tests in
`test/test_key_hold`).

Before this, Power was read only on an ext1 wake by Power itself. A hold that began
while the unit was awake was ignored, and one still down at sleep entry was left out
of the ext1 mask, so the unit slept on its timer and that timer wake did not read the
key either. At a short refresh interval that is a large part of every cycle.

* The refresh-key task samples GPIO3 every 10 ms from the start of `bl_init()`, so a
  hold is timed while the main task is blocked in Wi-Fi, a fetch, a draw or the setup
  page. A hold that woke the unit is timed from app start, about 0.35 s after the key
  went down.
* **1–5 s** joins the bottom keys' presses and is served the same way. On the setup
  page it closes the page and refreshes if a network is saved; with none saved there
  is nothing to fetch and it is dropped.
* **5–15 s and 15 s** write a request to checksummed RTC no-init memory and restart
  at once. The next boot carries it out right after opening the preferences.
* Sleep entry waits for a Power key that is down, so the hold is decided first.
* A hold that spans a restart keeps its start time.
* After the 15 s wipe the key counts again only once released, across restarts and
  deep sleep. A key pressed permanently (stuck, tight case) therefore wipes the unit
  once, 15 s after it goes down, and again after each full power loss.

Diagnosing a dead power key over USB: the `X4C: sleep: keys …` line ends with
`p3_low=N`, the number of samples in that wake with GPIO3 low. Hold Power while the
unit is awake: `p3_low=0` means the press does not reach GPIO3 (wiring or pin map),
above 0 means it does. The tap trace below keeps the same evidence for later: every wake
in which GPIO3 read low leaves a `power` line. A wake that ends in a restart leaves no
`cycle` line, but the boot after it records the hold.

## Deep sleep and the RTC clock lock

Enter deep sleep only through `startDeepSleep()` (`sleep_session.cpp`). ESP-IDF 5.5.2 stalls the other
core and then takes the lock behind `esp_rtc_get_time_us()`. If the key watcher was stalled while
holding it, the chip hangs and the interrupt watchdog restarts it (`Restarted unasked, reset reason 5`,
about 0.9 s after the `sleep` time in the tap trace). `startDeepSleep()` stops the key watcher first. A
new task that reads that clock must be stopped there too.

## Loading screen (the spinner)

Only a wake that is neither a timer wake nor a manual refresh draws it. It must never be what a wake
leaves behind (TRMN-84):

- A wake that fails to fetch or draw redraws the last cached image before sleeping, or shows an
  error screen when there is none (`replace_loading_screen()`).
- A restart nobody asked for (crash, watchdog, brownout, USB host reset) does not draw it. It sends
  `Restarted unasked, reset reason N` to the server's `/api/log` instead (N is `esp_reset_reason_t`).
- One TLS handshake may take 15 s (`NET_HANDSHAKE_TIMEOUT_MS`), then the fetch is retried in the
  same wake. The Arduino core's default is 120 s, longer than the 90 s network budget.

## Failed fetches

A wake has 90 s for all its network work (`net_budget.h`). Inside it (`fetch_ladder.h`):

- After two failed connections in a row, or one that took about 28 s, the device switches the radio
  off and joins Wi-Fi afresh with a new DHCP lease, once per wake. It is skipped with less than 20 s left.
- When the wake still fails, the next scheduled slot tries again. From the third failed wake in a row
  the wait is 5 minutes, so an outage doesn't drain the battery (`MAX_NEXT_SLOT_RETRIES`).
- Every GET that didn't work first time is logged and sent to `/api/log` after the next fetch that
  works; nothing is uploaded while the connection is down. Example:

  `HTTP GET recovered after 2 failed attempts: tcp(-1) 15.0s, tcp(-1) 15.0s [ap .. ch 1 -33 dBm, router silent]; Wi-Fi reconnect ok 3.2s; then ok [ap .. ch 1 -31 dBm, router answers]`

Each attempt shows the step it failed at: `wifi`, `dns`, `tcp`, `tls`, `response` (connected, no
answer), `http` (error status) or `body`. Reading it:

| Log | Points to |
|---|---|
| `router silent`, and the reconnect cures it | this wake's Wi-Fi connection |
| `router answers`, but `dns`, `tcp` or `tls` fails before and after the reconnect | the network beyond the router, or the server |
| `http(5xx)` | the server |

"Router answers" means any reply to a TCP connect on port 53. A router that drops it unanswered always
looks silent, so compare with the lines from working reconnects.

A second line, `Failed attempts: ...`, has each attempt's free memory and largest free block in bytes,
and for `tls` how far the handshake got before its socket was closed. Example:

  `Failed attempts: 1: heap 204000/131060, server_hello, sent 289 unacked 0, got 0; 2: heap ..`

The name is the handshake step it was at (`mbedtls_ssl_states`). `unacked` is the part of `sent` the
server never acknowledged, `resent` how often the oldest of it was repeated, `got` what the handshake
read and when it last did, `unread` what arrived but wasn't read, and `gap` means later data arrived
without the data before it. Reading it:

| Log | Points to |
|---|---|
| `unacked` equals `sent`, `got 0` | the device's data, or its acknowledgement, is lost on the way |
| `unacked 0`, `got 0` | the server got the first message and didn't answer, or its answer is lost |
| `gap`, or `got` stops part way | part of the server's answer is lost |
| `unread` above 0, or all of the answer read | the device |
| a much smaller heap or block than in other lines | memory on the device |

## Failed Wi-Fi joins

`WL Status: 6` follows every kind of failed join, so the line also has the driver's reason, time and
memory of each attempt, and what the scan after them found:

  `Connection failed! WL Status: 6; NO_AP_FOUND(201) 2.4s heap 210000/163840, ..; scan: 12 networks, not ours`

`timeout(0)` means 15 s without a refusal or an address. Joins that fail before one works are logged as
`Wi-Fi joined after N failed joins: ...`. All of it is stored, and sent after the next fetch that works.

## Refresh-key tap trace (diagnostics)

Taps are invisible over USB while they happen: opening the console resets the
chip, and the USB link drops in deep sleep. So the firmware records them itself
(`src/x4c_tap_trace.cpp`, format and ring in `lib/trmnl` `tap_trace`), in a
64-record ring in RTC no-init memory that survives deep sleep and the console's
chip reset. It adds no network traffic and no flash writes, so it does not
change the timings it measures.

**Reading it:** after tapping, plug in USB and open the console (115200). The
boot that follows is not a deep-sleep wake, so it prints the whole ring,
oldest first, between `X4C: tap trace: N records` and `X4C: tap trace: end`.

Times are RTC milliseconds (`esp_rtc_get_time_us() / 1000`), which keep
counting through deep sleep. "+N" values are ms since the wake's app start
(ROM + bootloader, about 0.35 s, are not included).

| Line | Fields |
|---|---|
| `cycle` (one per wake, at sleep entry) | `wake@` RTC ms of the wake; `reason` (3 = ext1 key, 4 = timer, 0 = reset); `ext1` wake mask; `wifi` / `fetch` / `dl` / `draw` / `sleep` phase times (`-` = not reached); `armed` sleep; `epoch` wall clock at sleep entry (convert any RTC time with `epoch - (sleep_rtc - t) / 1000`); `low_samples` key samples that read low; `task_presses` debounced presses; flags `deferred-in`, `deferred-out`, `manual`, `flashed`, `fast-rejoin`, `lease` |
| `press` | `@` RTC ms of the press; `src` = `task` (awake sampler), `boot-grace` (tapped before sampling started), `sleep-snapshot` (last check before sleep), `key-wake` (ext1, time = wake), `deferred-wake` (the 100 ms re-wake; time = the original press), `retry` (a failed manual fetch tried again); `phase` = `before-fetch`, `before-draw`, `after-fetch`, `sleep-entry`, `wake`; `keys` GPIO mask |
| `manual` | what the press led to: `press->fetch` and `press->flash` delays (`never` = no flash for it), `result` (3 = success), `second-fetch` when it needed a fetch of its own |
| `power` | the last Power press of a wake: `@` RTC ms when the key went down, `held`, `action` (`none` = a tap, `refresh`, `setup`, `wipe`), `from` (`asleep` = this press woke the unit), `wifi_saved`, `low_samples` (0 for `setup` and `wipe`, which are written by the boot after the restart) |

A tap that has no `press` line at its wall-clock time was missed. The `cycle`
line around that time tells whether the device was asleep, booting before the
key watcher started, or awake (`low_samples` > 0 with no press = shorter than
the 20 ms debounce).
