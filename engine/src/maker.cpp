#include "maker.hpp"
#include "pricing_core/market_fit.hpp"
#include "schedule.hpp"
#include <algorithm>
#include <cmath>

MakerSettings e9m_rule() { return MakerSettings{}; }

MakerSettings e10m_rule() {
    MakerSettings ms;
    ms.asks = true;
    ms.min_ask_e4 = 1000;      // at least 10 cents...
    ms.max_ask_e4 = 3400;      // ...and under 35
    ms.above_mean = false;
    ms.bids = true;
    ms.min_bid_e4 = 6600;      // above 65 cents...
    ms.max_bid_e4 = 9000;      // ...and at most 90
    ms.window_ms = 3'600'000;  // 60 minutes before settlement...
    ms.cutoff_ms = 1'800'000;  // ...to 30
    ms.skip_hours = {8, 9, 10, 11};
    return ms;
}

int64_t lowest_pay_e4(const MakerSettings& ms) {
    int64_t low = 10000;
    if (ms.asks) low = std::min(low, 10000 - ms.max_ask_e4);
    if (ms.bids) low = std::min(low, ms.min_bid_e4);
    return low;
}

Margin margin(const Distribution& d, double center, double strike, double delay_s, const MakerSettings& ms) {
    Margin g;
    if (!(d.width > 0)) return g;
    const double z = (d.mean - strike) / d.width;
    g.delta = pricing::shape_pdf(z, d.nu) / d.width;
    const double scale = d.sd > 0 ? d.width / d.sd : 1.0;
    g.dollar_vol = center * std::sqrt(d.var_per_s) * scale;
    const double moved = ms.k * g.delta * g.dollar_vol * std::sqrt(ms.latency_s + std::max(0.0, delay_s));
    g.m = std::max(double(ms.m0_e4) / 10000, moved);
    return g;
}

double data_delay_s(const Snapshot& s, double tick_s) {
    return (s.center_age_ms > 0 ? double(s.center_age_ms) / 1000 : 0.0) + tick_s;
}

std::string quote_blocked(const Snapshot& s, const MakerSettings& ms) {
    if (s.event.empty()) return "no markets for this hour";
    const int64_t left = s.settles_ms - s.at_ms;
    if (left > ms.window_ms) return "before the window";
    if (left <= ms.cutoff_ms) return "cutoff";
    if (!ms.skip_hours.empty()) {
        const int hour = ny_time(s.settles_ms / 1000).seconds / 3600;
        if (std::find(ms.skip_hours.begin(), ms.skip_hours.end(), hour) != ms.skip_hours.end())
            return "events settling at " + std::to_string(hour) + ":00 New York time are not quoted";
    }
    if (s.status != "ok") return s.why.empty() ? s.status : s.why;
    if (!s.center || !s.dist) return "no distribution";
    return "";
}

namespace {
// The sides of a strike whose best price is in the rule's range: {ask, bid}. Both also skip an empty side (-1).
std::pair<bool, bool> in_range(const Snapshot& s, const StrikeValue& v, const MakerSettings& ms, const std::set<std::string>* taken) {
    if (!v.market || !v.quote || !std::isfinite(v.p1) || (taken && taken->count(v.market->ticker))) return {false, false};
    const int64_t ask = v.quote->ask_e4, bid = v.quote->bid_e4;
    return {ms.asks && ask >= ms.min_ask_e4 && ask <= ms.max_ask_e4 && (!ms.above_mean || v.market->strike > s.dist->mean),
            ms.bids && bid >= ms.min_bid_e4 && bid <= ms.max_bid_e4};
}
}  // namespace

bool any_in_range(const Snapshot& s, const MakerSettings& ms, const std::set<std::string>* taken) {
    if (!s.center || !s.dist) return false;
    for (const StrikeValue& v : s.strikes) {
        const auto [ask_ok, bid_ok] = in_range(s, v, ms, taken);
        if (ask_ok || bid_ok) return true;
    }
    return false;
}

std::optional<Candidate> choose(const Snapshot& s, double delay_s, const MakerSettings& ms, const std::set<std::string>* taken) {
    std::optional<Candidate> best;
    if (!s.center || !s.dist) return best;
    // Strikes run low to high, so a tie keeps the lower one; edges within rounding error count as tied. A strike can't
    // qualify on both sides, since its bid is below its ask.
    auto consider = [&](const Candidate& c) {
        if (c.edge() < c.margin.m) return;
        if (!best || c.edge() > best->edge() + 1e-9) best = c;
    };
    for (size_t i = 0; i < s.strikes.size(); ++i) {
        const StrikeValue& v = s.strikes[i];
        const auto [ask_ok, bid_ok] = in_range(s, v, ms, taken);
        if (!ask_ok && !bid_ok) continue;
        const Margin g = margin(*s.dist, *s.center, v.market->strike, delay_s, ms);
        if (ask_ok) consider(Candidate{i, Buy::No, v.quote->ask_e4, v.quote->ask_size_e2, v.p1, g});
        if (bid_ok) consider(Candidate{i, Buy::Yes, v.quote->bid_e4, v.quote->bid_size_e2, v.p1, g});
    }
    return best;
}

std::string cancel_reason(const Snapshot& s, const std::string& ticker, Buy side, int64_t yes_e4, double delay_s,
                          const MakerSettings& ms) {
    if (s.status != "ok" || !s.center || !s.dist) return "data";
    if (s.settles_ms - s.at_ms <= ms.cutoff_ms) return "cutoff";
    auto it = std::find_if(s.strikes.begin(), s.strikes.end(),
                           [&](const StrikeValue& v) { return v.market && v.market->ticker == ticker; });
    if (it == s.strikes.end() || !it->quote || !std::isfinite(it->p1)) return "data";
    const Margin g = margin(*s.dist, *s.center, it->market->strike, delay_s, ms);
    const double price = double(yes_e4) / 10000;
    if (side == Buy::No) {
        if (price < it->p1 + g.m / 2) return "margin";
        if (it->quote->ask_e4 >= 0 && it->quote->ask_e4 < yes_e4) return "outbid";
    } else {
        if (price > it->p1 - g.m / 2) return "margin";
        if (it->quote->bid_e4 > yes_e4) return "outbid";
    }
    return "";
}
