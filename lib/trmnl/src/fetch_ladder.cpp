#include <fetch_ladder.h>

namespace {

void rejoin(NetBudget &budget, FetchLadderOps &ops, FetchTrace &trace) {
  const uint64_t started = ops.nowMs();
  trace.failures_before_rejoin = trace.failure_count;
  const bool joined = ops.rejoinWifi(netBudgetRemainingMs(budget, started) - NET_BUDGET_MIN_ATTEMPT_MS);
  trace.rejoin = joined ? FetchRejoin::Joined : FetchRejoin::Failed;
  trace.rejoin_ms = (uint32_t)(ops.nowMs() - started);
}

} // namespace

FetchOutcome runFetchLadder(NetBudget &budget, FetchLadderOps &ops, FetchTrace &trace) {
  uint8_t failed_connections = 0; // in a row
  for (uint8_t attempt = 1; attempt <= FETCH_TRACE_MAX_ATTEMPTS; ++attempt) {
    if (netBudgetExpired(budget, ops.nowMs())) return FetchOutcome::Abandoned;

    FetchAttempt failure = {};
    const uint64_t started = ops.nowMs();
    const FetchLadderOps::Result result = ops.attempt(failure);
    if (result == FetchLadderOps::Result::Ok) {
      trace.succeeded = true;
      if (trace.rejoin == FetchRejoin::Joined && !trace.rejoin_link.known) ops.readLink(trace.rejoin_link);
      return FetchOutcome::Ok;
    }

    failure.ms = (uint32_t)(ops.nowMs() - started);
    fetchTraceAddFailure(trace, failure);
    if (result == FetchLadderOps::Result::GiveUp) return FetchOutcome::Failed;

    if (fetchStepIsConnection(failure.step)) {
      ++failed_connections;
      if (!trace.first_link.known) ops.readLink(trace.first_link);
      if (trace.rejoin == FetchRejoin::Joined && !trace.rejoin_link.known) ops.readLink(trace.rejoin_link);
    } else {
      failed_connections = 0;
    }
    if (attempt == FETCH_TRACE_MAX_ATTEMPTS) break;

    if (ops.canRejoin() && netBudgetTakeRejoin(budget, ops.nowMs(), failed_connections)) {
      rejoin(budget, ops, trace);
      continue; // the join was the pause
    }

    // Do not spend the last of the budget on a pause the next attempt could not use.
    if (netBudgetRemainingMs(budget, ops.nowMs()) <= FETCH_RETRY_DELAY_MS + NET_BUDGET_MIN_ATTEMPT_MS)
      return FetchOutcome::Abandoned;
    ops.wait(FETCH_RETRY_DELAY_MS);
  }
  return netBudgetExpired(budget, ops.nowMs()) ? FetchOutcome::Abandoned : FetchOutcome::Failed;
}
