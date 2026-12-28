#pragma once

#include <fetch_trace.h>
#include <net_budget.h>
#include <stdint.h>

/**
 * The attempts one HTTP GET gets: up to FETCH_TRACE_MAX_ATTEMPTS, with one full Wi-Fi reconnect
 * after the first failed connections, all inside the wake's network budget.
 *
 * Repeating a failed connection on the same Wi-Fi join never worked on the X4 Classic, while the
 * next wake, which joins afresh, always did (TRMN-84).
 */

/// Pause before an attempt on the same Wi-Fi connection.
static constexpr uint32_t FETCH_RETRY_DELAY_MS = 2000;

/// Everything the ladder needs from the device, so tests can stand in for it.
class FetchLadderOps {
public:
  enum class Result { Ok, Retry, GiveUp };

  virtual ~FetchLadderOps() {}
  /// One request. On failure fills in `step` and `code`; the ladder times it.
  virtual Result attempt(FetchAttempt &failure) = 0;
  /// False when the request doesn't use the ESP32's own Wi-Fi.
  virtual bool canRejoin() = 0;
  /// Drops the Wi-Fi connection and joins afresh within `limit_ms`. False when it couldn't.
  virtual bool rejoinWifi(uint32_t limit_ms) = 0;
  /// The access point in use, and whether the router answers.
  virtual void readLink(FetchLink &link) = 0;
  virtual void wait(uint32_t ms) = 0;
  virtual uint64_t nowMs() = 0;
};

enum class FetchOutcome {
  Ok,
  Failed,    // every attempt failed, or a retry could not help
  Abandoned, // the wake's network budget ran out
};

/// `budget` must be started. Fills `trace`, which starts empty.
FetchOutcome runFetchLadder(NetBudget &budget, FetchLadderOps &ops, FetchTrace &trace);
