#pragma once

#include <stdint.h>

#ifdef BOARD_XTEINK_X4_CLASSIC
#include <key_hold.h>

// The X4 Classic power key's holds, in any state of the device:
//
//   1-5 s    fetch and full refresh, like the bottom keys   (on release)
//   5-15 s   open the setup page, every setting is kept     (on release)
//   15 s     wipe every setting, open the setup page        (while still held)
//
// The refresh-key task (x4c_refresh_keys) samples the key for the whole wake,
// so a hold is measured whatever the main task is blocked on. A refresh joins
// the refresh keys' presses. The other two are written to RTC memory and the
// chip restarts at once; the next boot carries them out before anything else.
// A hold that spans a restart keeps its start time.
//
// Taps and double-presses are not handled here: button.cpp reads them on a wake
// by the power key.

// Called by the refresh-key watcher: starts tracking, and feeds one sample.
// Neither logs (see the stack note in x4c_refresh_keys.cpp).
void x4c_power_key_start(uint32_t now_rtc_ms);
void x4c_power_key_sample(uint32_t now_rtc_ms);

// Returns and clears a refresh hold. `rtc_ms` (optional): when it was let go.
bool x4c_power_key_take_refresh(uint32_t *rtc_ms = nullptr);

// Carries out what a hold asked for before the restart. Call once per boot, with
// the preferences open and before the board hardware starts. A wipe restarts.
void x4c_power_key_run_request(void);

// The setup page's loop: a refresh hold closes the page when a network is saved
// (restarts into a manual refresh). With none saved there is nothing to fetch
// and the hold is dropped.
void x4c_power_key_poll_portal(void);

// Blocks while the key is held, until the hold has been decided. For sleep
// entry: a key that is down cannot be armed as a wake source, so sleeping
// through a hold would lose it. A stuck key (already acted on) does not block.
// Does not return when the hold asked for a restart.
void x4c_power_key_wait_released(void);

// Records this wake's last Power press in the tap trace, if GPIO3 read low at
// all. For sleep entry; a hold that restarts is recorded by the next boot.
void x4c_power_key_trace_sleep(void);

// Samples that read low this wake: 0 while the key is pressed means the press
// does not reach the GPIO.
uint16_t x4c_power_key_low_samples(void);
#endif // BOARD_XTEINK_X4_CLASSIC
