#include <key_hold.h>

void keyHoldInit(KeyHold &hold, bool level_low, uint32_t now_ms, uint32_t since_ms, bool ignored) {
  hold.down = level_low;
  hold.ignored = level_low && ignored;
  hold.run = 0;
  hold.since_ms = since_ms;
  hold.edge_ms = now_ms;
  hold.last_low_ms = now_ms;
}

KeyHoldAction keyHoldSample(KeyHold &hold, bool level_low, uint32_t now_ms, const KeyHoldTimes &times) {
  if (level_low) hold.last_low_ms = now_ms;

  if (level_low == hold.down) {
    hold.run = 0;
    if (hold.down && !hold.ignored && now_ms - hold.since_ms >= times.wipe_ms) {
      hold.ignored = true;
      return KeyHoldAction::WipeAll;
    }
    return KeyHoldAction::None;
  }

  if (hold.run == 0) hold.edge_ms = now_ms;
  if (++hold.run < (hold.down ? KEY_HOLD_RELEASE_SAMPLES : KEY_HOLD_PRESS_SAMPLES)) return KeyHoldAction::None;

  hold.run = 0;
  hold.down = level_low;
  if (level_low) {
    hold.since_ms = hold.edge_ms;
    hold.ignored = false;
    return KeyHoldAction::None;
  }

  const bool ignored = hold.ignored;
  hold.ignored = false;
  if (ignored) return KeyHoldAction::None;
  const uint32_t held_ms = hold.last_low_ms - hold.since_ms;
  if (held_ms > times.clear_wifi_ms) return KeyHoldAction::ClearWifi;
  if (held_ms > times.refresh_ms) return KeyHoldAction::Refresh;
  return KeyHoldAction::None;
}
