#include <stdio.h>
#include <wifi_join_trace.h>

WifiJoinTrace &wifiJoinTrace(void) {
  static WifiJoinTrace trace = {};
  return trace;
}

void wifiJoinTraceReset(void) { wifiJoinTrace() = WifiJoinTrace(); }

void wifiJoinTraceAddFailure(WifiJoinTrace &trace, const WifiJoinFailure &failure) {
  if (trace.failure_count < WIFI_JOIN_TRACE_MAX_FAILURES) trace.failures[trace.failure_count] = failure;
  if (trace.failure_count < UINT8_MAX) trace.failure_count++;
}

String wifiJoinTraceText(const WifiJoinTrace &trace) {
  String text;
  char part[112];
  for (uint8_t i = 0; i < trace.failure_count && i < WIFI_JOIN_TRACE_MAX_FAILURES; i++) {
    const WifiJoinFailure &failure = trace.failures[i];
    snprintf(part, sizeof(part), "%s%.32s(%u) %u.%us heap %u/%u", i > 0 ? ", " : "",
             failure.reason ? failure.reason : "?", (unsigned)failure.code, (unsigned)(failure.ms / 1000),
             (unsigned)(failure.ms % 1000 / 100), (unsigned)failure.free_heap, (unsigned)failure.largest_block);
    text += part;
  }
  if (trace.failure_count > WIFI_JOIN_TRACE_MAX_FAILURES) {
    snprintf(part, sizeof(part), ", +%u more", (unsigned)(trace.failure_count - WIFI_JOIN_TRACE_MAX_FAILURES));
    text += part;
  }
  if (trace.scanned) {
    if (trace.networks < 0)
      snprintf(part, sizeof(part), "; scan failed (%d)", (int)trace.networks);
    else if (trace.seen)
      snprintf(part, sizeof(part), "; scan: %d networks, ours on ap %s ch %u %d dBm", (int)trace.networks, trace.ap,
               (unsigned)trace.channel, (int)trace.rssi);
    else
      snprintf(part, sizeof(part), "; scan: %d networks, not ours", (int)trace.networks);
    text += part;
  }
  return text;
}
