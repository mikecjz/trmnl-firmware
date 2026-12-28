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

struct FetchAttempt {
  FetchStep step;
  int code; // HTTP status, or HTTPClient's negative error
  uint32_t ms;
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
