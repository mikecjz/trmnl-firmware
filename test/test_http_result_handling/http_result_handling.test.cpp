#include "../../src/http_result_handling.cpp" // the native env builds lib/trmnl only, so the test brings the module

#include <unity.h>

void test_success_and_non_errors_are_not_failures(void) {
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_SUCCESS));
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_NO_ERR));
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_NO_REGISTER));
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_RESET));
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_PLUGIN_NOT_ATTACHED));
}

void test_image_host_failure_is_not_a_failure(void) {
  TEST_ASSERT_FALSE(requestIsFailure(HTTPS_IMAGE_DOWNLOAD_FAILED));
}

void test_api_errors_are_failures(void) {
  TEST_ASSERT_TRUE(requestIsFailure(HTTPS_UNABLE_TO_CONNECT));
  TEST_ASSERT_TRUE(requestIsFailure(HTTPS_TIMED_OUT));
  TEST_ASSERT_TRUE(requestIsFailure(HTTPS_IMAGE_FILE_TOO_BIG));
}

void test_success_resets_the_count(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_SUCCESS, false, 3, 20) == RequestFailureAction::ResetCount);
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_IMAGE_DOWNLOAD_FAILED, false, 2, 20) == RequestFailureAction::ResetCount);
}

void test_manual_wake_failure_shows_now(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_UNABLE_TO_CONNECT, true, 2, 20) == RequestFailureAction::ShowNow);
}

void test_timer_wake_failure_stays_quiet_up_to_the_limit(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, MAX_NEXT_SLOT_RETRIES + 1, 20) ==
                   RequestFailureAction::StayQuiet);
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, MAX_QUIET_SLOW_RETRIES - 1, 20) ==
                   RequestFailureAction::StayQuiet);
}

// One bad wake must not cost a 5 minute wait (TRMN-84)
void test_the_first_failed_wakes_retry_at_the_next_slot(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_RESPONSE_CODE_INVALID, false, 1, 20) ==
                   RequestFailureAction::RetryNextSlot);
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, MAX_NEXT_SLOT_RETRIES, 20) ==
                   RequestFailureAction::RetryNextSlot);
}

// The next slot of a slow schedule is later than the retry wait
void test_a_slow_schedule_keeps_the_retry_wait(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, 1, SHORT_TERM_SLOW_RETRY_INTERVAL) ==
                   RequestFailureAction::RetryNextSlot);
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, 1, SHORT_TERM_SLOW_RETRY_INTERVAL + 1) ==
                   RequestFailureAction::StayQuiet);
}

// An outage of any length, then a fetch that works: the count applyRetryPolicy() keeps
void test_an_outage_backs_off_and_success_starts_over(void) {
  uint8_t failed_wakes = 1;
  int next_slot = 0, quiet = 0;
  for (; failed_wakes < MAX_QUIET_SLOW_RETRIES; failed_wakes++) {
    const RequestFailureAction action = requestFailureAction(HTTPS_RESPONSE_CODE_INVALID, false, failed_wakes, 20);
    if (action == RequestFailureAction::RetryNextSlot) {
      TEST_ASSERT_EQUAL(0, quiet); // never back to fast retries during the outage
      next_slot++;
    }
    if (action == RequestFailureAction::StayQuiet) quiet++;
  }
  TEST_ASSERT_EQUAL(MAX_NEXT_SLOT_RETRIES, next_slot);
  TEST_ASSERT_EQUAL(MAX_QUIET_SLOW_RETRIES - 1 - MAX_NEXT_SLOT_RETRIES, quiet);

  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_SUCCESS, false, failed_wakes, 20) == RequestFailureAction::ResetCount);
}

void test_timer_wake_failure_shows_the_error_after_the_limit(void) {
  TEST_ASSERT_TRUE(requestFailureAction(HTTPS_TIMED_OUT, false, MAX_QUIET_SLOW_RETRIES, 20) ==
                   RequestFailureAction::ShowError);
}

void test_error_screens(void) {
  TEST_ASSERT_EQUAL(WIFI_INTERNAL_ERROR, requestErrorScreen(HTTPS_RESPONSE_CODE_INVALID, false));
  TEST_ASSERT_EQUAL(WIFI_INTERNAL_ERROR, requestErrorScreen(HTTPS_CLIENT_FAILED, true));
  TEST_ASSERT_EQUAL(IMAGE_DOWNLOAD_FAILED, requestErrorScreen(HTTPS_IMAGE_DOWNLOAD_FAILED, false));
  TEST_ASSERT_EQUAL(MSG_FORMAT_ERROR, requestErrorScreen(HTTPS_WRONG_IMAGE_FORMAT, false));
  TEST_ASSERT_EQUAL(WIFI_IMAGE_TIMEOUT, requestErrorScreen(HTTPS_TIMED_OUT, false));
  TEST_ASSERT_EQUAL(NONE, requestErrorScreen(HTTPS_SUCCESS, false));
}

void test_weak_signal_blames_the_wifi(void) {
  TEST_ASSERT_EQUAL(API_UNABLE_TO_CONNECT, requestErrorScreen(HTTPS_UNABLE_TO_CONNECT, false));
  TEST_ASSERT_EQUAL(WIFI_WEAK, requestErrorScreen(HTTPS_UNABLE_TO_CONNECT, true));
  TEST_ASSERT_EQUAL(API_SIZE_ERROR, requestErrorScreen(HTTPS_WRONG_IMAGE_SIZE, false));
  TEST_ASSERT_EQUAL(WIFI_WEAK, requestErrorScreen(HTTPS_WRONG_IMAGE_SIZE, true));
}

void process() {
  UNITY_BEGIN();
  RUN_TEST(test_success_and_non_errors_are_not_failures);
  RUN_TEST(test_image_host_failure_is_not_a_failure);
  RUN_TEST(test_api_errors_are_failures);
  RUN_TEST(test_success_resets_the_count);
  RUN_TEST(test_manual_wake_failure_shows_now);
  RUN_TEST(test_timer_wake_failure_stays_quiet_up_to_the_limit);
  RUN_TEST(test_the_first_failed_wakes_retry_at_the_next_slot);
  RUN_TEST(test_a_slow_schedule_keeps_the_retry_wait);
  RUN_TEST(test_an_outage_backs_off_and_success_starts_over);
  RUN_TEST(test_timer_wake_failure_shows_the_error_after_the_limit);
  RUN_TEST(test_error_screens);
  RUN_TEST(test_weak_signal_blames_the_wifi);
  UNITY_END();
}

void setUp(void) {}
void tearDown(void) {}

int main(int argc, char **argv) {
  process();
  return 0;
}
