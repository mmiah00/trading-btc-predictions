#include "pricer.hpp"
#include <pricing_core/pricing.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

Snapshot price(int64_t now_ms, const Market& market, const KalshiBooks& books, const Params* params) {
    Snapshot s;
    s.at_ms = now_ms;
    s.settles_ms = next_settlement(now_ms);
    const int64_t now_ns = now_ms * 1'000'000;
    // Live from the engine's own feed, a second is priced 150 ms after it with everything received by then, so an input
    // can be slightly newer than the second: it counts as 0 ms old.
    if (market.center_recv_ns() > 0) s.center_age_ms = std::max<int64_t>(0, (now_ns - market.center_recv_ns()) / 1'000'000);
    s.center = market.center(now_ns, kIndexMaxAgeMs * 1'000'000);
    s.prints = market.window_prints(now_ms);
    if (params_usable(params, now_ms)) s.params = params;
    if (s.center) s.dist = distribution(s.params, *s.center, now_ms, s.prints);
    if (books.last_recv_ns() > 0) s.book_age_ms = std::max<int64_t>(0, (now_ns - books.last_recv_ns()) / 1'000'000);

    const auto markets = books.event_markets(s.settles_ms);
    if (!markets.empty()) s.event = markets.front()->event;
    for (const MarketInfo* m : markets) {
        StrikeValue v;
        v.market = m;
        v.p1 = s.dist ? pricing::shape_cdf((s.dist->mean - m->strike) / s.dist->width, s.dist->nu) : std::numeric_limits<double>::quiet_NaN();
        v.quote = books.quote(m->ticker);
        if (v.quote) ++s.books_trusted;
        s.strikes.push_back(v);
    }

    // The first thing that stops it being ok.
    if (!s.center) s.why = s.center_age_ms < 0 ? "no index" : "index older than 10 s";
    else if (!params) s.why = "no forecast";
    else if (!s.params) s.why = params->made_ms > now_ms ? "forecast made later" : params->close_ms > s.settles_ms ? "forecast for a later hour" : "forecast older than 11 minutes";
    else if (markets.empty()) s.why = "no markets for this hour";
    if (!s.why.empty()) return s;  // "off"
    s.status = forecast_status(s.params, now_ms);
    if (s.status == "settling") s.why = "final minute";
    else if (s.status == "halted") s.why = "release hour";
    return s;
}

bool worth_logging(const StrikeValue& s) {
    if (std::isfinite(s.p1) && s.p1 >= 0.001 && s.p1 <= 0.999) return true;
    if (!s.quote) return false;
    auto open = [](int64_t p) { return p >= 200 && p <= 9800; };
    return open(s.quote->bid_e4) || open(s.quote->ask_e4);
}
