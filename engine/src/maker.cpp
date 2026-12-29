#include "maker.hpp"
#include "pricing_core/market_fit.hpp"
#include <algorithm>
#include <cmath>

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
    if (s.status != "ok") return s.why.empty() ? s.status : s.why;
    if (!s.center || !s.dist) return "no distribution";
    return "";
}

std::optional<Candidate> choose(const Snapshot& s, double delay_s, const MakerSettings& ms) {
    std::optional<Candidate> best;
    double best_edge = 0;
    if (!s.center || !s.dist) return best;
    for (size_t i = 0; i < s.strikes.size(); ++i) {
        const StrikeValue& v = s.strikes[i];
        if (!v.market || !v.quote || !std::isfinite(v.p1)) continue;
        const int64_t ask = v.quote->ask_e4;
        if (ask < ms.min_ask_e4 || ask > ms.max_ask_e4) continue;  // also skips an empty side (-1)
        if (!(v.market->strike > s.dist->mean)) continue;
        const Margin g = margin(*s.dist, *s.center, v.market->strike, delay_s, ms);
        const double edge = double(ask) / 10000 - v.p1;
        if (edge < g.m) continue;
        // Strikes run low to high, so a tie keeps the lower one; edges within rounding error count as tied.
        if (!best || edge > best_edge + 1e-9) {
            best = Candidate{i, ask, v.quote->ask_size_e2, v.p1, g};
            best_edge = edge;
        }
    }
    return best;
}

std::string cancel_reason(const Snapshot& s, const std::string& ticker, int64_t price_e4, double delay_s,
                          const MakerSettings& ms) {
    if (s.status != "ok" || !s.center || !s.dist) return "data";
    if (s.settles_ms - s.at_ms <= ms.cutoff_ms) return "cutoff";
    auto it = std::find_if(s.strikes.begin(), s.strikes.end(),
                           [&](const StrikeValue& v) { return v.market && v.market->ticker == ticker; });
    if (it == s.strikes.end() || !it->quote || !std::isfinite(it->p1)) return "data";
    const Margin g = margin(*s.dist, *s.center, it->market->strike, delay_s, ms);
    if (double(price_e4) / 10000 < it->p1 + g.m / 2) return "margin";
    if (it->quote->ask_e4 >= 0 && it->quote->ask_e4 < price_e4) return "outbid";
    return "";
}
