#pragma once
// The cancel-latency probe's parts that need no network (plan Decision 85; `kalshi_live latency-probe`): where a 1c bid
// can rest without filling, and the summary of what was timed.
#include "kalshi_json.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Where a 1c YES bid rests far behind the book: on the hourly event settling next with at least `min_left_ms` to go,
// the active strike with the highest best YES bid, if that bid is at least `min_bid_e4` (30c). The 1c bid then sits
// 29 ticks or more below the best bid, never crosses an offer, and fills only if someone sells YES at 1c that others
// are paying 30c or more for: it can lose at most 1c. Ties go to the lower strike. nullopt if no strike qualifies.
std::optional<Quote> probe_strike(const std::vector<Quote>& qs, int64_t now_ms, int64_t min_left_ms = 15 * 60'000,
                                  int64_t min_bid_e4 = 3000);

// Median, 95th percentile (both by nearest rank: the smallest value with at least that share of the sample at or below
// it) and largest of a sample of times in milliseconds. All 0 for an empty sample.
struct LatencyStats {
    size_t n = 0;
    double median = 0, p95 = 0, max = 0;
};
LatencyStats latency_stats(std::vector<double> ms);

// One line per timed request in the probe's CSV:
//   ms       when the request was sent (Unix milliseconds)
//   cycle    the probe's cycle, from 1
//   what     create, cancel, trigger (the order group's trigger, canceling the order in it) or reset (the group's)
//   ticker   the market
//   status   Kalshi's HTTP status (0: no reply)
//   rest_ms  from sending the request to the reply's headers
//   ws_ms    from sending it to the private WebSocket's report: the order resting (create) or canceled (cancel,
//            trigger); empty when none came within 3 s, or for reset
//   reused   1 if the request went on a kept-alive connection, 0 if a new TCP and TLS connection came first
//   detail   Kalshi's error code, or what else happened
inline const char* kProbeHeader = "ms,cycle,what,ticker,status,rest_ms,ws_ms,reused,detail";
