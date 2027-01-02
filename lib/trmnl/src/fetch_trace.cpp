#include <fetch_trace.h>
#include <stdio.h>

const char *fetchStepName(FetchStep step) {
  switch (step) {
  case FetchStep::Wifi:
    return "wifi";
  case FetchStep::Dns:
    return "dns";
  case FetchStep::Tcp:
    return "tcp";
  case FetchStep::Tls:
    return "tls";
  case FetchStep::Connect:
    return "connect";
  case FetchStep::Response:
    return "response";
  case FetchStep::Http:
    return "http";
  case FetchStep::Body:
    return "body";
  default:
    return "none";
  }
}

bool fetchStepIsConnection(FetchStep step) {
  switch (step) {
  case FetchStep::Dns:
  case FetchStep::Tcp:
  case FetchStep::Tls:
  case FetchStep::Connect:
  case FetchStep::Response:
  case FetchStep::Body: // stalled part way
    return true;
  default:
    return false;
  }
}

void fetchTraceAddFailure(FetchTrace &trace, const FetchAttempt &failure) {
  if (trace.failure_count >= FETCH_TRACE_MAX_ATTEMPTS) return;
  trace.failures[trace.failure_count++] = failure;
}

namespace {

String seconds(uint32_t ms) {
  char text[16];
  snprintf(text, sizeof(text), "%u.%us", (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
  return String(text);
}

String failuresText(const FetchTrace &trace, uint8_t from, uint8_t to) {
  String text;
  for (uint8_t i = from; i < to; i++) {
    char step[32];
    snprintf(step, sizeof(step), "%s%s(%d) ", i > from ? ", " : "", fetchStepName(trace.failures[i].step),
             trace.failures[i].code);
    text += String(step) + seconds(trace.failures[i].ms);
  }
  return text;
}

String linkText(const FetchLink &link) {
  if (!link.known) return "";
  char text[80];
  snprintf(text, sizeof(text), " [ap %s ch %u %d dBm, router %s]", link.ap, (unsigned)link.channel, (int)link.rssi,
           link.gateway_answers ? "answers" : "silent");
  return String(text);
}

// mbedtls_ssl_states up to the end of a TLS 1.2 handshake
String tlsStateName(uint8_t state) {
  static const char *const NAMES[] = {
    "hello_request", "client_hello",  "server_hello", "server_cert",  "server_key", "cert_request", "server_done",
    "client_cert",   "client_key",    "cert_verify",  "client_ccs",   "client_fin", "server_ccs",   "server_fin",
  };
  if (state < sizeof(NAMES) / sizeof(NAMES[0])) return NAMES[state];
  char text[12];
  snprintf(text, sizeof(text), "state %u", (unsigned)state);
  return String(text);
}

String tlsText(const TlsProgress &tls) {
  char text[64];
  String line = ", " + tlsStateName(tls.state);
  snprintf(text, sizeof(text), ", sent %u", (unsigned)tls.sent);
  line += text;
  if (tls.tcp_known) {
    snprintf(text, sizeof(text), " unacked %u", (unsigned)tls.unacked);
    line += text;
    if (tls.retransmits > 0) {
      snprintf(text, sizeof(text), " resent %u", (unsigned)tls.retransmits);
      line += text;
    }
  } else {
    line += " tcp gone";
  }
  snprintf(text, sizeof(text), ", got %u", (unsigned)tls.received);
  line += text;
  if (tls.received > 0) line += " by " + seconds(tls.last_read_ms);
  if (tls.unread > 0) {
    snprintf(text, sizeof(text), " unread %u", (unsigned)tls.unread);
    line += text;
  }
  if (tls.gap) line += " gap";
  return line;
}

} // namespace

String fetchTraceText(const FetchTrace &trace) {
  const bool rejoin_tried = trace.rejoin != FetchRejoin::NotTried;
  const uint8_t before = rejoin_tried ? trace.failures_before_rejoin : trace.failure_count;
  String text = failuresText(trace, 0, before) + linkText(trace.first_link);
  if (rejoin_tried) {
    text += trace.rejoin == FetchRejoin::Joined ? "; Wi-Fi reconnect ok " : "; Wi-Fi reconnect failed ";
    text += seconds(trace.rejoin_ms);
  }
  if (trace.failure_count > before) text += "; then " + failuresText(trace, before, trace.failure_count);
  if (trace.succeeded) text += "; then ok";
  return text + linkText(trace.rejoin_link);
}

String fetchTraceDetail(const FetchTrace &trace) {
  String text;
  bool connection_failed = false;
  for (uint8_t i = 0; i < trace.failure_count; i++) {
    const FetchAttempt &failure = trace.failures[i];
    connection_failed |= fetchStepIsConnection(failure.step);
    char heap[48];
    snprintf(heap, sizeof(heap), "%s%u: heap %u/%u", i > 0 ? "; " : "", (unsigned)(i + 1), (unsigned)failure.free_heap,
             (unsigned)failure.largest_block);
    text += heap;
    if (failure.step == FetchStep::Tls && failure.tls.known) text += tlsText(failure.tls);
  }
  return connection_failed ? text : String("");
}
