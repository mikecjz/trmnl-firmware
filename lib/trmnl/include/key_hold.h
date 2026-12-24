#pragma once

#include <stdint.h>

/**
 * Measures how long one active-low key is held, from samples taken while the
 * device is awake, and says what that hold asks for.
 *
 * The two shorter holds are decided when the key is let go; the longest one is
 * decided as soon as it is reached, with the key still down. A key that was
 * acted on that way, or that is ignored from the start (stuck), counts again
 * only after it has been released.
 *
 * Works on timestamps, not sample counts, so a stalled sampler (flash erase)
 * does not shorten a hold. Plain aggregate, unit-tested natively.
 */

enum class KeyHoldAction : uint8_t { None = 0, Refresh = 1, ClearWifi = 2, WipeAll = 3 };

struct KeyHoldTimes {
  uint32_t refresh_ms;    ///< longer than this: Refresh (shorter is a tap: None)
  uint32_t clear_wifi_ms; ///< longer than this: ClearWifi
  uint32_t wipe_ms;       ///< this long: WipeAll
};

/// Low samples in a row that start a hold, and high samples that end it. The
/// release side is longer so a bouncy contact does not cut a long hold in two.
static constexpr uint8_t KEY_HOLD_PRESS_SAMPLES = 2;
static constexpr uint8_t KEY_HOLD_RELEASE_SAMPLES = 5;

struct KeyHold {
  bool down;            ///< debounced: the key is held
  bool ignored;         ///< held, but does not count until released
  uint8_t run;          ///< consecutive samples that disagree with `down`
  uint32_t since_ms;    ///< when the key went down
  uint32_t edge_ms;     ///< first sample of `run`
  uint32_t last_low_ms; ///< last sample that read low
};

/// Starts tracking. A key that is already down counts from `since_ms`, or not at
/// all until released when `ignored`.
void keyHoldInit(KeyHold &hold, bool level_low, uint32_t now_ms, uint32_t since_ms, bool ignored);

/// Feeds one sample. Returns the action this sample completed, once per hold.
KeyHoldAction keyHoldSample(KeyHold &hold, bool level_low, uint32_t now_ms, const KeyHoldTimes &times);
