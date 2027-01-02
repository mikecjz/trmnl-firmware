#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

/**
 * What one HTTP GET went through when it did not work first time (TRMN-84).
 *
 * "Connection refused (-1)" is all HTTPClient says about a failed DNS lookup, TCP connect or TLS
 * handshake. This keeps the step, the access point and whether the router still answered, so the
 * log can tell a bad Wi-Fi connection from a network or server problem.
 */

/// The step an attempt failed at.
enum class FetchStep : uint8_t {
  None,
  Wifi,     // not joined, and no reconnect left
  Dns,      // looking up the host
  Tcp,      // connecting to it
  Tls,      // the handshake
  Connect,  // one of the three above, from a client that doesn't report which
  Response, // connected, but no answer
  Http,     // answered with an error status
  Body,     // answered, but the body didn't arrive or is unusable
};

const char *fetchStepName(FetchStep step);

/// True for the steps a fresh Wi-Fi connection could cure.
bool fetchStepIsConnection(FetchStep step);

struct FetchLink {
  char ap[18]; // BSSID, "aa:bb:cc:dd:ee:ff"
  uint8_t channel;
  int8_t rssi;
  bool gateway_answers;
  bool known;
};

/// How far a failed TLS handshake got, read just before its socket is closed. The byte counts are of
/// this connection, TLS records included.
struct TlsProgress {
  bool known;
  uint8_t state;         // mbedtls_ssl_states: what the handshake was waiting for or doing
  uint32_t sent;         // handed to the TCP stack
  uint32_t received;     // read by the handshake
  uint32_t last_read_ms; // since the handshake started; 0 when nothing was read
  bool tcp_known;        // the fields below; false when the connection was already gone
  uint32_t unacked;      // of `sent`: what the other end has not acknowledged
  uint8_t retransmits;   // of the oldest unacknowledged data
  uint32_t unread;       // received, but not read by the handshake
  bool gap;              // later data arrived while earlier data is missing
};

struct FetchAttempt {
  FetchStep step;
  int code; // HTTP status, or HTTPClient's negative error
  uint32_t ms;
  uint32_t free_heap; // at the failure: before a failed handshake is cleaned up, else just after
  uint32_t largest_block;
  TlsProgress tls; // for FetchStep::Tls
};

enum class FetchRejoin : uint8_t { NotTried, Failed, Joined };

static constexpr uint8_t FETCH_TRACE_MAX_ATTEMPTS = 5;

struct FetchTrace {
  FetchAttempt failures[FETCH_TRACE_MAX_ATTEMPTS];
  uint8_t failure_count;
  uint8_t failures_before_rejoin; // valid once rejoin is not NotTried
  FetchRejoin rejoin;
  uint32_t rejoin_ms;
  FetchLink first_link;  // at the first failure
  FetchLink rejoin_link; // at the first failure after the reconnect, or when it cured the fetch
  bool succeeded;
};

void fetchTraceAddFailure(FetchTrace &trace, const FetchAttempt &failure);

/// One line, for example:
/// "dns(-1) 14.0s, dns(-1) 14.0s [ap aa:.. ch 1 -33 dBm, router silent]; Wi-Fi reconnect ok 3.2s;
///  then ok [ap aa:.. ch 1 -31 dBm, router answers]"
String fetchTraceText(const FetchTrace &trace);

/// The memory and TLS progress of each failed attempt, for a second line (one would not fit), for example:
/// "1: heap 204000/131060, server_hello, sent 289 unacked 0, got 0; 2: heap ..". Empty when no attempt
/// failed on its connection.
String fetchTraceDetail(const FetchTrace &trace);
