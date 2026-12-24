#include <key_hold.h>
#include <unity.h>

static const KeyHoldTimes TIMES = {1000, 5000, 15000};
static uint32_t now_ms;

// Samples every 10 ms for `ms`; returns the only action seen (fails on a second one).
static KeyHoldAction feed(KeyHold &hold, bool level_low, uint32_t ms) {
  KeyHoldAction seen = KeyHoldAction::None;
  for (uint32_t t = 0; t < ms; t += 10) {
    now_ms += 10;
    const KeyHoldAction action = keyHoldSample(hold, level_low, now_ms, TIMES);
    if (action == KeyHoldAction::None) continue;
    TEST_ASSERT_EQUAL(KeyHoldAction::None, seen);
    seen = action;
  }
  return seen;
}

static KeyHold released() {
  KeyHold hold;
  keyHoldInit(hold, false, now_ms, now_ms, false);
  return hold;
}

static KeyHoldAction holdFor(uint32_t ms) {
  KeyHold hold = released();
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, ms));
  return feed(hold, false, 200);
}

void test_hold_ranges_act_on_release() {
  TEST_ASSERT_EQUAL(KeyHoldAction::None, holdFor(200));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, holdFor(1000));
  TEST_ASSERT_EQUAL(KeyHoldAction::Refresh, holdFor(1100));
  TEST_ASSERT_EQUAL(KeyHoldAction::Refresh, holdFor(4900));
  TEST_ASSERT_EQUAL(KeyHoldAction::OpenSetup, holdFor(5100));
  TEST_ASSERT_EQUAL(KeyHoldAction::OpenSetup, holdFor(14900));
}

void test_wipe_fires_while_held_and_only_once() {
  KeyHold hold = released();
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, 14900));
  TEST_ASSERT_EQUAL(KeyHoldAction::WipeAll, feed(hold, true, 200));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, 60000));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, false, 200));
  // A new hold after the release counts again.
  feed(hold, true, 2000);
  TEST_ASSERT_EQUAL(KeyHoldAction::Refresh, feed(hold, false, 200));
}

void test_two_taps_are_not_a_hold() {
  KeyHold hold = released();
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, 600));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, false, 100));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, 600));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, false, 200));
}

void test_bounce_does_not_split_a_hold() {
  KeyHold hold = released();
  feed(hold, true, 3000);
  feed(hold, false, 30);
  feed(hold, true, 3000);
  TEST_ASSERT_EQUAL(KeyHoldAction::OpenSetup, feed(hold, false, 200));
}

void test_key_down_at_start_counts_from_the_given_time() {
  // Woken by the key, or a hold carried over a restart.
  KeyHold hold;
  keyHoldInit(hold, true, now_ms, now_ms - 4000, false);
  feed(hold, true, 1500);
  TEST_ASSERT_EQUAL(KeyHoldAction::OpenSetup, feed(hold, false, 200));
}

void test_ignored_key_needs_a_release_first() {
  KeyHold hold;
  keyHoldInit(hold, true, now_ms, now_ms, true);
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, true, 60000));
  TEST_ASSERT_EQUAL(KeyHoldAction::None, feed(hold, false, 200));
  feed(hold, true, 6000);
  TEST_ASSERT_EQUAL(KeyHoldAction::OpenSetup, feed(hold, false, 200));
}

void test_stalled_sampler_and_clock_wrap() {
  now_ms = UINT32_MAX - 1000;
  KeyHold hold = released();
  feed(hold, true, 100);
  now_ms += 3000; // no samples for 3 s
  feed(hold, true, 100);
  TEST_ASSERT_EQUAL(KeyHoldAction::Refresh, feed(hold, false, 200));
}

int main(int argc, char **argv) {
  now_ms = 100000;
  UNITY_BEGIN();
  RUN_TEST(test_hold_ranges_act_on_release);
  RUN_TEST(test_wipe_fires_while_held_and_only_once);
  RUN_TEST(test_two_taps_are_not_a_hold);
  RUN_TEST(test_bounce_does_not_split_a_hold);
  RUN_TEST(test_key_down_at_start_counts_from_the_given_time);
  RUN_TEST(test_ignored_key_needs_a_release_first);
  RUN_TEST(test_stalled_sampler_and_clock_wrap);
  return UNITY_END();
}
