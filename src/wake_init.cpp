#include <Arduino.h>
#include <ArduinoLog.h>
#include <WifiCaptive.h>
#include <battery.h>
#include <board_config.h>
#include <button.h>
#include <display.h>
#include <filesystem.h>
#include <globals.h>
#include <misc/buzzer.h>
#include <misc/sensor.h>
#include <pins.h>
#include <power.h>
#include <preferences_persistence.h>
#include <sleep_session.h>
#include <touch_i2c_lock.h>
#include <trmnl_log.h>
#include <wake_init.h>
#ifdef BOARD_XTEINK_X4_CLASSIC
#include <x4c_power_key.h>
#include <x4c_refresh_keys.h>
#include <x4c_tap_trace.h>
#endif

#include "messages.h"

#ifdef BOARD_TRMNL_X
#include <Wire.h>

#include "touchbar_actions.h"
#else
// Create stub functions for the touchbar workaround
void iqs323_task_i2c_lock(void) {}
void iqs323_task_i2c_unlock(void) {}
#endif // !BOARD_TRMNL_X

void wait_for_serial() {
#ifdef WAIT_FOR_SERIAL
  int idx = 0;
  unsigned long start = millis();
  while (millis() - start < 2000) {
    if (Serial) break;
    delay(100);
    idx++;
  }
  Log_info("## Waited for serial.. %d ms", idx * 100);
#endif
}

uint32_t bootEarly(void) {
#ifdef BOARD_SEEED_STICKY
  pinMode(45, OUTPUT); // power hold (DATA)
  pinMode(46, OUTPUT); // power lock (CLK)
  digitalWrite(45, 1);
  digitalWrite(46, 0);
  digitalWrite(46, 1); // Hold the battery power enabled for after the user releases the power button
#endif
#ifdef BOARD_TRMNL_X
  uint32_t init_time = esp_cpu_get_cycle_count() / esp_rom_get_cpu_ticks_per_us();
#else
  awake_time_limit_start(); // not on the X, which waits on purpose: "ready to ship" and shipment sleep
  uint32_t init_time = micros();
  startup_time = init_time / 1000L; // convert to milliseconds
#endif
  // Serial logging is on when the portal or the server turned it on (on by default in dev firmware)
  bool verbose_logging = read_verbose_logging();
  set_verbose_logging(verbose_logging);
#ifdef WAIT_FOR_SERIAL
  if (verbose_logging) wait_for_serial();
#endif
  Log_info("BL init success");
  return init_time;
}

void initPeripherals(void) {
  hw_config_init(DEVICE_MODEL);
  pins_init();
  buzzer().init();
#ifdef BOARD_TRMNL_X
  touchbar_log_wake_stub_status();
#endif

#if defined(BOARD_SEEED_XIAO_ESP32C3)
  delay(2000);

  if (digitalRead(PIN_INTERRUPT) == LOW) {
    Log_info("Boot button pressed during startup, opening the settings portal...");
    WifiCaptivePortal.requestPortal();
  }
#endif
}

WakeContext readWakeContext(void) {
  wakeup_reason = esp_sleep_get_wakeup_cause();
  bool should_show_error_now =
    (wakeup_reason != ESP_SLEEP_WAKEUP_TIMER); // don't immediately show errors on timer wakeup
  bool gpio_wakeup = (wakeup_reason == ESP_SLEEP_WAKEUP_GPIO || wakeup_reason == ESP_SLEEP_WAKEUP_EXT0 ||
                      wakeup_reason == ESP_SLEEP_WAKEUP_EXT1);
  Log.info("%s [%d]: Wake reason: %d\r\n", __FILE__, __LINE__, (int)wakeup_reason);
  return WakeContext{wakeup_reason, gpio_wakeup, should_show_error_now};
}

void openPreferences(void) {
  Log_info("preferences start");
  bool res = preferences.begin("data", false);
  if (res) {
    Log_info("preferences init success (%d free entries)", preferences.freeEntries());
  } else {
    Log_fatal("preferences init failed");
    ESP.restart();
  }
  Log_info("preferences end");
}

#ifndef BOARD_TRMNL_X
void startBoardHardware(const WakeContext &wake, uint32_t init_time) {
  bool double_click = false;
#ifdef BOARD_XTEINK_X4_CLASSIC
  button_log_wake_source();
  // The key watcher already runs (bl_init() starts it first thing).
  x4c_tap_trace_boot();
  X4cKeyPress deferred_press = {0, 0, false};
  uint8_t deferred_attempt = 0;
  if (x4c_refresh_keys_take_deferred(&deferred_press, &deferred_attempt)) {
    // The last wake saw a refresh key as it was going to sleep (or its manual
    // fetch failed) and woke straight back up for it: this is that manual refresh.
    force_full_refresh = true;
    Log_info("Deferred refresh key press: manual fetch + hard refresh requested");
    x4c_tap_trace_press(deferred_attempt > 0 ? TapSource::Retry : TapSource::DeferredWake, TapPhase::Wake,
                        deferred_press.rtc_ms, deferred_press.key_mask);
    x4c_refresh_keys_owe(deferred_press, deferred_attempt);
  }
#endif
  if (wake.gpio) {
    Log_info("GPIO wakeup detected (%d)", wake.reason);
#ifdef BOARD_XTEINK_X4_CLASSIC
    // The four bottom keys are the manual refresh button: wake, fetch
    // /api/display and redraw with a forced full refresh. The power button keeps
    // its press-duration menu, so only bottom-key-only wakes skip
    // read_button_presses().
    const bool refresh_key = button_wake_came_from_refresh_key();
    if (refresh_key) {
      force_full_refresh = true;
      Log_info("Refresh key wake: manual fetch + hard refresh requested");
      // The press happened while the chip slept; the wake is the closest time known.
      const X4cKeyPress wake_press = {
          x4c_tap_trace_wake_rtc_ms(), (uint16_t)(esp_sleep_get_ext1_wakeup_status() & X4C_REFRESH_KEY_MASK), false};
      x4c_tap_trace_press(TapSource::KeyWake, TapPhase::Wake, wake_press.rtc_ms, wake_press.key_mask);
      x4c_refresh_keys_owe(wake_press, 0);
    }
    if (!refresh_key || button_wake_came_from_power_key()) {
      ButtonPressResult button = read_button_presses();
      wait_for_serial();
      double_click = button_wake_act(button);
      if (button == Hold) {
        // The key is up; give the sampling task time to debounce the release. A
        // longer hold than this one's 1-5 s restarts the chip here instead.
        uint32_t hold_rtc_ms = 0;
        bool refresh_hold = false;
        for (int i = 0; i < 20 && !refresh_hold; i++) {
          delay(10);
          refresh_hold = x4c_power_key_take_refresh(&hold_rtc_ms);
        }
        if (refresh_hold) {
          force_full_refresh = true;
          Log_info("Power key held 1-5 s: manual fetch + hard refresh requested");
          const X4cKeyPress hold_press = {hold_rtc_ms, (uint16_t)(1u << X4C_KEY_POWER_GPIO), false};
          x4c_tap_trace_press(TapSource::KeyWake, TapPhase::Wake, hold_press.rtc_ms, hold_press.key_mask);
          x4c_refresh_keys_owe(hold_press, 0);
        }
      }
    } else {
      wait_for_serial();
    }
#else
    ButtonPressResult button = read_button_presses();
    wait_for_serial();
    double_click = button_wake_act(button);
#endif
  } else {
    wait_for_serial();
    Log_info("Non-GPIO wakeup (%d) -> didn't read buttons", wake.reason);
  }

  // After the button: the SCD41's sample wait is a light sleep, which overwrites the wakeup cause
  sensor().init(pDevice);

  if (double_click) button_wake_run_special_function();
  // Read the battery voltage BEFORE the display or WiFi is turned on
  battery_voltage = battery().readVoltage(pDevice);
#ifdef BOARD_XTEINK_X4_CLASSIC
  // GPIO21 STAT is the only charger signal on this board; feed it into the same
  // Battery-Charging / status path the touchbar boards use.
  battery_charging = (power().chargingStatus() == ChargingStatus::CHARGING);
  Log_info("BATTERY CHARGING: %s", battery_charging ? "YES" : "NO");
#endif

  // EPD init
  // EPD clear
  Log.info("%s [%d]: Display init\r\n", __FILE__, __LINE__);
  display_init();

  // Mount SPIFFS
  filesystem_init();
}
#else // BOARD_TRMNL_X
void startBoardHardware(const WakeContext &wake, uint32_t init_time) {
  Log.info("%s [%d]: Display init\r\n", __FILE__, __LINE__);
  iqs323_task_i2c_lock();
  display_init();
  otg_turn_off(); // Since OTG function was commented out, need to ensure that OTG is turned off
  iqs323_task_i2c_unlock();
  filesystem_init();

  Wire.setClock(100000);

  // After the button: the SCD41's sample wait is a light sleep, which overwrites the wakeup cause
  sensor().init(pDevice);

  touchbar_start(wake.reason, wake.gpio);

  Log_info("init time: %ld us", init_time);

  // Read the gauge before the panel draws load current, and before the logo
  // is drawn so its battery icon has a snapshot to read.
  battery_count = detect_battery_count();
  battery_charging = (power().chargingStatus() == ChargingStatus::CHARGING);
  Log_info("BATTERY COUNT: %d", battery_count);
  Log_info("BATTERY CHARGING: %s", battery_charging ? "YES" : "NO");

  battery().gaugeInit();
  battery_voltage = battery().readVoltage(); // Read the battery voltage BEFORE WiFi is turned on
}
#endif // BOARD_TRMNL_X

void logVersions(void) {
  Log_info("Firmware version %s", Messages::firmware_version().c_str());
  Log_info("Arduino version %d.%d.%d", ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  Log_info("ESP-IDF version %d.%d.%d", ESP_IDF_VERSION_MAJOR, ESP_IDF_VERSION_MINOR, ESP_IDF_VERSION_PATCH);
  list_files();
  log_nvs_usage();
}
