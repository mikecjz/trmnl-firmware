#include <string.h>
#include <unity.h>
#include <wifi_join_trace.h>

static const WifiJoinFailure NOT_FOUND = {"NO_AP_FOUND", 201, 2450, 210000, 163840};

void setUp(void) { wifiJoinTraceReset(); }
void tearDown(void) {}

void test_each_failure_shows_its_reason_time_and_memory(void) {
  WifiJoinTrace &trace = wifiJoinTrace();
  wifiJoinTraceAddFailure(trace, NOT_FOUND);
  wifiJoinTraceAddFailure(trace, {"timeout", 0, 15000, 209000, 131060});
  TEST_ASSERT_EQUAL_STRING("NO_AP_FOUND(201) 2.4s heap 210000/163840, timeout(0) 15.0s heap 209000/131060",
                           wifiJoinTraceText(trace).c_str());
}

void test_the_scan_says_whether_the_network_was_there(void) {
  WifiJoinTrace &trace = wifiJoinTrace();
  wifiJoinTraceAddFailure(trace, NOT_FOUND);
  trace.scanned = true;
  trace.networks = 12;
  TEST_ASSERT_NOT_NULL(strstr(wifiJoinTraceText(trace).c_str(), "; scan: 12 networks, not ours"));
  trace.seen = true;
  strcpy(trace.ap, "aa:bb:cc:dd:ee:ff");
  trace.channel = 1;
  trace.rssi = -80;
  TEST_ASSERT_NOT_NULL(
    strstr(wifiJoinTraceText(trace).c_str(), "; scan: 12 networks, ours on ap aa:bb:cc:dd:ee:ff ch 1 -80 dBm"));
  trace.networks = -2;
  TEST_ASSERT_NOT_NULL(strstr(wifiJoinTraceText(trace).c_str(), "; scan failed (-2)"));
}

void test_a_reset_forgets_the_earlier_joins(void) {
  wifiJoinTraceAddFailure(wifiJoinTrace(), NOT_FOUND);
  wifiJoinTraceReset();
  TEST_ASSERT_EQUAL(0, wifiJoinTrace().failure_count);
  TEST_ASSERT_EQUAL_STRING("", wifiJoinTraceText(wifiJoinTrace()).c_str());
}

// log_impl() cuts a message at 512 bytes
void test_many_failures_fit_a_log_message(void) {
  WifiJoinTrace &trace = wifiJoinTrace();
  for (int i = 0; i < 18; i++)
    wifiJoinTraceAddFailure(trace, {"ASSOC_COMEBACK_TIME_TOO_LONG_AND_MORE", 208, 15000, 210000, 163840});
  trace.scanned = trace.seen = true;
  trace.networks = 120;
  strcpy(trace.ap, "aa:bb:cc:dd:ee:ff");
  trace.channel = 13;
  trace.rssi = -100;
  const String text = wifiJoinTraceText(trace);
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), ", +14 more; scan"));
  TEST_ASSERT_LESS_THAN(450, text.length());
}

int main(int argc, char **argv) {
  UNITY_BEGIN();
  RUN_TEST(test_each_failure_shows_its_reason_time_and_memory);
  RUN_TEST(test_the_scan_says_whether_the_network_was_there);
  RUN_TEST(test_a_reset_forgets_the_earlier_joins);
  RUN_TEST(test_many_failures_fit_a_log_message);
  return UNITY_END();
}
