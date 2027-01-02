#include "probe.hpp"
#include <algorithm>
#include <cmath>

std::optional<Quote> probe_strike(const std::vector<Quote>& qs, int64_t now_ms, int64_t min_left_ms, int64_t min_bid_e4) {
    int64_t close = 0;
    for (const auto& q : qs)
        if (q.status == "active" && q.close_ms >= now_ms + min_left_ms && (close == 0 || q.close_ms < close)) close = q.close_ms;
    std::optional<Quote> best;
    for (const auto& q : qs) {
        if (q.status != "active" || q.close_ms != close || q.bid_e2 <= 0 || q.yes_bid_e4 < min_bid_e4) continue;
        if (!best || q.yes_bid_e4 > best->yes_bid_e4 || (q.yes_bid_e4 == best->yes_bid_e4 && q.strike < best->strike)) best = q;
    }
    return best;
}

LatencyStats latency_stats(std::vector<double> ms) {
    LatencyStats s;
    s.n = ms.size();
    if (ms.empty()) return s;
    std::sort(ms.begin(), ms.end());
    auto rank = [&](double share) { return ms[size_t(std::max(1.0, std::ceil(share * double(ms.size())))) - 1]; };
    s.median = rank(0.5);
    s.p95 = rank(0.95);
    s.max = ms.back();
    return s;
}
