#include <x4c_power_key.h>

#ifdef BOARD_XTEINK_X4_CLASSIC

#include <Arduino.h>
#include <WifiCaptive.h>
#include <bl.h>
#include <config.h>
#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <globals.h>
#include <x4c_refresh_keys.h>
#include <x4c_tap_trace.h>

namespace {
  constexpr KeyHoldTimes kTimes = {BUTTON_MEDIUM_HOLD_TIME, BUTTON_HOLD_TIME, BUTTON_SOFT_RESET_TIME};
  constexpr uint32_t kMagic = 0x50575233; // "PWR3"
  // A carried-over hold older than this is not one: it would have wiped by now.
  constexpr uint32_t kMaxCarriedHoldMs = 2 * BUTTON_SOFT_RESET_TIME;
  constexpr uint32_t kRestartTaskStackBytes = 4096;

  enum HoldState : uint32_t { HOLD_NONE = 0, HOLD_RUNNING = 1, HOLD_DONE = 2 };

  // Not initialized on any reset: survives deep sleep and restarts. Random after
  // power-on, hence the checksum: a random value must never read as a wipe.
  struct Retained {
    uint32_t magic;
    uint32_t state;    // HoldState of the key when last sampled
    uint32_t since_ms; // RTC ms when a running hold started
    uint32_t request;  // KeyHoldAction for the next boot
    uint32_t down_ms;  // when that request's hold began (since_ms moves on at the next boot)
    uint32_t held_ms;  // how long that request's hold was, for the tap trace
    uint32_t asleep;   // 1 when that hold woke the device
    uint32_t check;
  };
  RTC_NOINIT_ATTR Retained s_retained;

  portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
  KeyHold s_hold = {};
  bool s_started = false;
  volatile bool s_restarting = false;
  bool s_refresh = false;
  uint32_t s_refresh_rtc_ms = 0;
  uint16_t s_low_samples = 0;
  // The last press that ended this wake, for the tap trace.
  KeyHoldAction s_last_action = KeyHoldAction::None;
  uint32_t s_last_since_ms = 0;
  uint32_t s_last_held_ms = 0;
  // The press being timed is the one that woke the device.
  bool s_wake_press = false;
  bool s_last_asleep = false;

  uint32_t checksum(const Retained &r) {
    return ~(r.magic ^ (r.state * 0x9E3779B1u) ^ (r.since_ms * 0x85EBCA77u) ^ (r.request * 0xC2B2AE3Du) ^
             (r.held_ms * 0x27D4EB2Fu) ^ (r.asleep * 0x165667B1u) ^ (r.down_ms * 0x9E3779B9u));
  }

  bool retained_valid() { return s_retained.magic == kMagic && s_retained.check == checksum(s_retained); }

  // Call inside s_lock.
  void retain(uint32_t state, uint32_t since_ms, KeyHoldAction request) {
    s_retained.magic = kMagic;
    s_retained.state = state;
    s_retained.since_ms = since_ms;
    s_retained.request = static_cast<uint32_t>(request);
    s_retained.check = checksum(s_retained);
  }

  bool key_low() { return gpio_get_level(static_cast<gpio_num_t>(X4C_KEY_POWER_GPIO)) == 0; }

  void restart_task(void *) {
    esp_restart();
    vTaskDelete(nullptr);
  }

  // esp_restart() runs the Wi-Fi shutdown handlers, which need more stack than
  // the sampling task has. The request is already stored, so a restart that is
  // delayed or replaced by another reset does not lose it.
  void restart_from_sampler() {
    if (xTaskCreate(restart_task, "x4c_restart", kRestartTaskStackBytes, nullptr, 2, nullptr) != pdPASS) esp_restart();
  }
} // namespace

void x4c_power_key_start(uint32_t now_rtc_ms) {
  pinMode(X4C_KEY_POWER_GPIO, INPUT_PULLUP);
  delayMicroseconds(50); // let the pull-up settle before the first read
  const bool low = key_low();
  const bool woke = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1 &&
                    (esp_sleep_get_ext1_wakeup_status() & (1ULL << X4C_KEY_POWER_GPIO)) != 0;

  taskENTER_CRITICAL(&s_lock);
  s_wake_press = low && woke;
  uint32_t since_ms = now_rtc_ms;
  bool ignored = false;
  KeyHoldAction request = KeyHoldAction::None;
  if (retained_valid()) {
    request = static_cast<KeyHoldAction>(s_retained.request);
    if (s_retained.state == HOLD_RUNNING && now_rtc_ms - s_retained.since_ms < kMaxCarriedHoldMs) {
      since_ms = s_retained.since_ms;
    }
    ignored = s_retained.state == HOLD_DONE;
  }
  keyHoldInit(s_hold, low, now_rtc_ms, since_ms, ignored);
  retain(!low ? HOLD_NONE : (ignored ? HOLD_DONE : HOLD_RUNNING), since_ms, request);
  s_started = true;
  taskEXIT_CRITICAL(&s_lock);
}

void x4c_power_key_sample(uint32_t now_rtc_ms) {
  const bool low = key_low();

  taskENTER_CRITICAL(&s_lock);
  if (low && s_low_samples < UINT16_MAX) s_low_samples++;
  const bool was_down = s_hold.down;
  const KeyHoldAction action = keyHoldSample(s_hold, low, now_rtc_ms, kTimes);
  const bool restart = action == KeyHoldAction::OpenSetup || action == KeyHoldAction::WipeAll;
  if (action != KeyHoldAction::None || (was_down && !s_hold.down && s_last_since_ms != s_hold.since_ms)) {
    s_last_action = action;
    s_last_since_ms = s_hold.since_ms;
    s_last_held_ms = s_hold.last_low_ms - s_hold.since_ms;
    s_last_asleep = s_wake_press;
  }
  if (was_down && !s_hold.down) s_wake_press = false;
  if (action == KeyHoldAction::Refresh) {
    s_refresh = true;
    s_refresh_rtc_ms = now_rtc_ms;
  }
  if (restart) {
    s_restarting = true;
    s_retained.down_ms = s_last_since_ms;
    s_retained.held_ms = s_last_held_ms;
    s_retained.asleep = s_last_asleep ? 1 : 0;
  }
  if (restart || s_hold.down != was_down) {
    const uint32_t state = !s_hold.down ? HOLD_NONE : (s_hold.ignored ? HOLD_DONE : HOLD_RUNNING);
    retain(state, s_hold.since_ms, restart ? action : static_cast<KeyHoldAction>(s_retained.request));
  }
  taskEXIT_CRITICAL(&s_lock);

  if (restart) restart_from_sampler();
}

bool x4c_power_key_take_refresh(uint32_t *rtc_ms) {
  taskENTER_CRITICAL(&s_lock);
  const bool taken = s_refresh;
  s_refresh = false;
  if (taken && rtc_ms) *rtc_ms = s_refresh_rtc_ms;
  taskEXIT_CRITICAL(&s_lock);
  return taken;
}

void x4c_power_key_run_request(void) {
  // A hold carried over from before this boot can already have ended in a request
  // of its own: leave it to the boot after the restart that is on its way.
  while (s_restarting)
    delay(10);

  taskENTER_CRITICAL(&s_lock);
  const KeyHoldAction request = static_cast<KeyHoldAction>(s_retained.request);
  const Retained hold = s_retained;
  retain(s_retained.state, s_retained.since_ms, KeyHoldAction::None);
  taskEXIT_CRITICAL(&s_lock);

  // The restart cut that wake's own trace records short, so the hold is recorded here.
  if (request == KeyHoldAction::OpenSetup || request == KeyHoldAction::WipeAll) {
    x4c_tap_trace_hold(static_cast<uint8_t>(request), hold.asleep != 0, WifiCaptivePortal.isSaved(), hold.down_ms,
                       hold.held_ms, 0);
  }

  switch (request) {
  case KeyHoldAction::None:
    break;
  case KeyHoldAction::Refresh:
    esp_log_write(ESP_LOG_WARN, "X4C", "power key: setup page closed for a manual refresh\n");
    force_full_refresh = true;
    break;
  case KeyHoldAction::OpenSetup:
    esp_log_write(ESP_LOG_WARN, "X4C", "power key: held 5-15 s, opening the setup page, saved networks kept\n");
    WifiCaptivePortal.requestPortal(); // this boot opens the setup page
    break;
  case KeyHoldAction::WipeAll:
    esp_log_write(ESP_LOG_WARN, "X4C", "power key: held 15 s, wiping all settings\n");
    resetDeviceCredentials(); // restarts
    break;
  }
}

void x4c_power_key_poll_portal(void) {
  if (!x4c_power_key_take_refresh()) return;
  if (!WifiCaptivePortal.isSaved()) return;
  WifiCaptivePortal.clearPortalRequest();
  taskENTER_CRITICAL(&s_lock);
  // A longer hold's request must win over this one.
  if (s_retained.request == static_cast<uint32_t>(KeyHoldAction::None)) {
    retain(s_retained.state, s_retained.since_ms, KeyHoldAction::Refresh);
  }
  taskEXIT_CRITICAL(&s_lock);
  esp_restart();
}

void x4c_power_key_wait_released(void) {
  if (!s_started) return;
  for (;;) {
    const bool low = key_low();
    taskENTER_CRITICAL(&s_lock);
    const bool waiting = s_restarting || (!s_hold.ignored && (low || s_hold.down));
    taskEXIT_CRITICAL(&s_lock);
    if (!waiting) return;
    delay(10);
  }
}

void x4c_power_key_trace_sleep(void) {
  if (s_low_samples == 0) return;
  x4c_tap_trace_hold(static_cast<uint8_t>(s_last_action), s_last_asleep, WifiCaptivePortal.isSaved(), s_last_since_ms,
                     s_last_held_ms, s_low_samples);
}

uint16_t x4c_power_key_low_samples(void) { return s_low_samples; }

#endif // BOARD_XTEINK_X4_CLASSIC
