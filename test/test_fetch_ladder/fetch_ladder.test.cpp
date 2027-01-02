#include <fetch_ladder.h>
#include <string.h>
#include <unity.h>

// A device on a simulated clock. Attempts fail while `broken`; a reconnect may cure that.
class FakeDevice : public FetchLadderOps {
public:
  uint64_t now = 5000; // the budget is anchored some way into the wake
  bool broken = true;
  bool rejoin_cures = false;
  bool rejoin_works = true;
  uint32_t failure_ms = 15000;
  uint32_t rejoin_ms = 3000;
  int fail_first = -1; // >= 0: only this many attempts fail, with no reconnect needed
  FetchStep step = FetchStep::Tcp;
  int code = -1;
  Result failure_result = Result::Retry;

  int attempts = 0;
  int attempts_before_rejoin = 0;
  int rejoins = 0;
  uint32_t rejoin_limit = 0;

  Result attempt(FetchAttempt &failure) override {
    attempts++;
    const bool fails = fail_first >= 0 ? attempts <= fail_first : broken;
    if (!fails) {
      now += 1000;
      return Result::Ok;
    }
    now += failure_ms;
    failure.step = step;
    failure.code = code;
    return failure_result;
  }
  bool has_wifi = true;
  bool canRejoin() override { return has_wifi; }
  bool rejoinWifi(uint32_t limit_ms) override {
    rejoins++;
    rejoin_limit = limit_ms;
    attempts_before_rejoin = attempts;
    now += rejoin_ms;
    if (rejoin_works && rejoin_cures) broken = false;
    return rejoin_works;
  }
  void readLink(FetchLink &link) override {
    strcpy(link.ap, "aa:bb:cc:dd:ee:ff");
    link.channel = 1;
    link.rssi = -33;
    link.gateway_answers = !broken;
    link.known = true;
  }
  void wait(uint32_t ms) override { now += ms; }
  uint64_t nowMs() override { return now; }
};

static const uint64_t STARTED = 5000;

static FetchOutcome fetch(FakeDevice &device, FetchTrace &trace) {
  NetBudget budget = {};
  netBudgetStart(budget, device.now, NET_BUDGET_LIMIT_MS);
  return runFetchLadder(budget, device, trace);
}

void test_a_working_fetch_leaves_no_trace(void) {
  FakeDevice device;
  device.broken = false;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(1, device.attempts);
  TEST_ASSERT_EQUAL(0, device.rejoins);
  TEST_ASSERT_EQUAL(0, trace.failure_count);
}

void test_one_failed_connection_is_retried_without_a_reconnect(void) {
  FakeDevice device;
  device.fail_first = 1;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(0, device.rejoins);
  TEST_ASSERT_EQUAL_STRING("tcp(-1) 15.0s [ap aa:bb:cc:dd:ee:ff ch 1 -33 dBm, router silent]; then ok",
                           fetchTraceText(trace).c_str());
}

void test_a_reconnect_after_two_failures_recovers_the_wake(void) {
  FakeDevice device;
  device.rejoin_cures = true;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(1, device.rejoins);
  TEST_ASSERT_EQUAL(2, device.attempts_before_rejoin);
  TEST_ASSERT_EQUAL(3, device.attempts);
  TEST_ASSERT_LESS_THAN(40000, device.now - STARTED);
  TEST_ASSERT_EQUAL_STRING("tcp(-1) 15.0s, tcp(-1) 15.0s [ap aa:bb:cc:dd:ee:ff ch 1 -33 dBm, router silent]; "
                           "Wi-Fi reconnect ok 3.0s; then ok [ap aa:bb:cc:dd:ee:ff ch 1 -33 dBm, router answers]",
                           fetchTraceText(trace).c_str());
}

void test_an_outage_reconnects_once_and_stays_in_the_budget(void) {
  FakeDevice device;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) != FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(1, device.rejoins);
  TEST_ASSERT_FALSE(trace.succeeded);
  TEST_ASSERT_TRUE(trace.rejoin == FetchRejoin::Joined);
  TEST_ASSERT_LESS_OR_EQUAL(NET_BUDGET_LIMIT_MS, device.now - STARTED);
}

void test_a_failed_reconnect_is_recorded(void) {
  FakeDevice device;
  device.rejoin_works = false;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) != FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(1, device.rejoins);
  TEST_ASSERT_TRUE(trace.rejoin == FetchRejoin::Failed);
  TEST_ASSERT_NOT_NULL(strstr(fetchTraceText(trace).c_str(), "; Wi-Fi reconnect failed 3.0s; then tcp(-1)"));
}

// TCP and TLS stalling in one attempt: 30 s each, so two would leave too little
void test_one_very_slow_failure_is_enough_to_reconnect(void) {
  FakeDevice device;
  device.failure_ms = 30000;
  device.rejoin_cures = true;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Ok);
  TEST_ASSERT_EQUAL(1, device.attempts_before_rejoin);
}

void test_a_reconnect_is_told_to_end_inside_the_budget(void) {
  FakeDevice device;
  FetchTrace trace = {};
  fetch(device, trace);
  // two 15 s attempts and one pause are gone by then
  TEST_ASSERT_EQUAL_UINT32(NET_BUDGET_LIMIT_MS - 32000 - NET_BUDGET_MIN_ATTEMPT_MS, device.rejoin_limit);
}

void test_no_reconnect_without_time_for_it(void) {
  FakeDevice device;
  device.failure_ms = NET_BUDGET_LIMIT_MS - NET_BUDGET_MIN_REJOIN_MS + 1;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Abandoned);
  TEST_ASSERT_EQUAL(0, device.rejoins);
}

void test_a_server_error_does_not_reconnect(void) {
  FakeDevice device;
  device.step = FetchStep::Http;
  device.code = 502;
  device.failure_ms = 200;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Failed);
  TEST_ASSERT_EQUAL(FETCH_TRACE_MAX_ATTEMPTS, device.attempts);
  TEST_ASSERT_EQUAL(0, device.rejoins);
  TEST_ASSERT_EQUAL_STRING("http(502) 0.2s, http(502) 0.2s, http(502) 0.2s, http(502) 0.2s, http(502) 0.2s",
                           fetchTraceText(trace).c_str());
}

void test_a_modem_connection_does_not_touch_the_wifi(void) {
  FakeDevice device;
  device.has_wifi = false;
  FetchTrace trace = {};
  fetch(device, trace);
  TEST_ASSERT_EQUAL(0, device.rejoins);
  TEST_ASSERT_TRUE(trace.rejoin == FetchRejoin::NotTried);
}

void test_a_hopeless_failure_is_not_retried(void) {
  FakeDevice device;
  device.step = FetchStep::Http;
  device.code = 404;
  device.failure_result = FetchLadderOps::Result::GiveUp;
  FetchTrace trace = {};
  TEST_ASSERT_TRUE(fetch(device, trace) == FetchOutcome::Failed);
  TEST_ASSERT_EQUAL(1, device.attempts);
}

void test_the_image_download_shares_the_one_reconnect(void) {
  FakeDevice device;
  NetBudget budget = {};
  netBudgetStart(budget, device.now, NET_BUDGET_LIMIT_MS);
  device.failure_ms = 1000;
  FetchTrace api = {}, image = {};
  runFetchLadder(budget, device, api);
  runFetchLadder(budget, device, image);
  TEST_ASSERT_EQUAL(1, device.rejoins);
  TEST_ASSERT_TRUE(image.rejoin == FetchRejoin::NotTried);
}

// log_impl() cuts a message at 512 bytes, and the text shares it with about 150 of other detail
void test_the_longest_trace_fits_a_log_message(void) {
  FakeDevice device;
  device.step = FetchStep::Response;
  device.code = -11;
  FetchTrace trace = {};
  fetch(device, trace);
  TEST_ASSERT_LESS_THAN(350, fetchTraceText(trace).length());
}

static FetchAttempt stalledHandshake(void) {
  FetchAttempt failure = {};
  failure.step = FetchStep::Tls;
  failure.code = -1;
  failure.ms = 15000;
  failure.free_heap = 204000;
  failure.largest_block = 131060;
  failure.tls.known = true;
  failure.tls.state = 2;
  failure.tls.sent = 289;
  failure.tls.tcp_known = true;
  return failure;
}

void test_the_detail_tells_where_a_handshake_stalled(void) {
  FetchTrace trace = {};
  FetchAttempt failure = stalledHandshake();
  fetchTraceAddFailure(trace, failure); // acknowledged, but no answer

  failure.tls.unacked = 289; // never arrived
  failure.tls.retransmits = 6;
  fetchTraceAddFailure(trace, failure);

  failure = stalledHandshake(); // part of the answer is missing
  failure.tls.state = 3;
  failure.tls.received = 1440;
  failure.tls.last_read_ms = 120;
  failure.tls.unread = 20;
  failure.tls.gap = true;
  fetchTraceAddFailure(trace, failure);

  failure = stalledHandshake();
  failure.tls.tcp_known = false;
  failure.tls.state = 27;
  fetchTraceAddFailure(trace, failure);

  TEST_ASSERT_EQUAL_STRING("1: heap 204000/131060, server_hello, sent 289 unacked 0, got 0; "
                           "2: heap 204000/131060, server_hello, sent 289 unacked 289 resent 6, got 0; "
                           "3: heap 204000/131060, server_cert, sent 289 unacked 0, got 1440 by 0.1s unread 20 gap; "
                           "4: heap 204000/131060, state 27, sent 289 tcp gone, got 0",
                           fetchTraceDetail(trace).c_str());
}

void test_the_detail_shows_memory_for_other_connection_failures_only(void) {
  FetchTrace trace = {};
  FetchAttempt failure = {};
  failure.step = FetchStep::Http;
  failure.free_heap = 1000;
  failure.largest_block = 500;
  fetchTraceAddFailure(trace, failure);
  TEST_ASSERT_EQUAL_STRING("", fetchTraceDetail(trace).c_str());
  failure.step = FetchStep::Tcp;
  fetchTraceAddFailure(trace, failure);
  TEST_ASSERT_EQUAL_STRING("1: heap 1000/500; 2: heap 1000/500", fetchTraceDetail(trace).c_str());
}

void test_the_longest_detail_fits_a_log_message(void) {
  FetchTrace trace = {};
  FetchAttempt failure = stalledHandshake();
  failure.tls.state = 1;
  failure.tls.unacked = 289;
  failure.tls.retransmits = 12;
  failure.tls.received = 3600;
  failure.tls.last_read_ms = 14900;
  failure.tls.gap = true;
  for (int i = 0; i < FETCH_TRACE_MAX_ATTEMPTS; i++)
    fetchTraceAddFailure(trace, failure);
  TEST_ASSERT_LESS_THAN(490, fetchTraceDetail(trace).length());
}

void setUp(void) {}
void tearDown(void) {}

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_a_working_fetch_leaves_no_trace);
  RUN_TEST(test_one_failed_connection_is_retried_without_a_reconnect);
  RUN_TEST(test_a_reconnect_after_two_failures_recovers_the_wake);
  RUN_TEST(test_an_outage_reconnects_once_and_stays_in_the_budget);
  RUN_TEST(test_a_failed_reconnect_is_recorded);
  RUN_TEST(test_one_very_slow_failure_is_enough_to_reconnect);
  RUN_TEST(test_a_reconnect_is_told_to_end_inside_the_budget);
  RUN_TEST(test_no_reconnect_without_time_for_it);
  RUN_TEST(test_a_server_error_does_not_reconnect);
  RUN_TEST(test_a_modem_connection_does_not_touch_the_wifi);
  RUN_TEST(test_a_hopeless_failure_is_not_retried);
  RUN_TEST(test_the_image_download_shares_the_one_reconnect);
  RUN_TEST(test_the_longest_trace_fits_a_log_message);
  RUN_TEST(test_the_detail_tells_where_a_handshake_stalled);
  RUN_TEST(test_the_detail_shows_memory_for_other_connection_failures_only);
  RUN_TEST(test_the_longest_detail_fits_a_log_message);
  return UNITY_END();
}
