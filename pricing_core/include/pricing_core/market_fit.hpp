#pragma once
// The distribution implied by Kalshi's strike ladder (COMPLETE-PLAN.md, Section 6.8).
//
// Each strike's YES bid and ask form an interval. A fitted probability inside it costs almost
// nothing; outside, the cost grows with the distance, weighted by 1/spread. The cost is
// quadratic for small misses and linear beyond `huber`, so one stale quote cannot drag the fit.
// Many curves can fit inside every interval, so a weak pull towards the mids picks one.
#include "pricing.hpp"
#include <array>
#include <numeric>
#include <vector>

namespace pricing {

struct FitOptions {
    double nu = std::numeric_limits<double>::infinity();  // tail shape; infinity is normal
    bool fit_nu = false;      // estimate nu as well, between 3 and infinity
    double fixed_sd = 0;      // above 0: hold the width and fit only the center
    double mid_pull = 0.02;   // weight of the pull towards mids, relative to the interval cost
    double huber = 0.02;      // miss, in probability, beyond which the cost becomes linear
    double min_spread = 0.01; // spreads below this count as this
};

struct MarketFit {
    bool ok = false;          // false: too few usable strikes, or no convergence
    bool crossed = false;     // a bid exceeds the ask of the same or a lower strike (halt condition)
    double mean = std::numeric_limits<double>::quiet_NaN();
    double sd = std::numeric_limits<double>::quiet_NaN();
    double nu = std::numeric_limits<double>::quiet_NaN();
    double cost = std::numeric_limits<double>::quiet_NaN();
    int strikes = 0;          // strikes with any usable quote
    int two_sided = 0;        // strikes with a real bid and a real ask: these set center and width
    int outside = 0;          // strikes whose fitted probability lies outside bid-ask
    double max_miss = 0;      // largest such distance
};

inline double shape_pdf(double z, double nu) {
    if (std::isinf(nu)) return std::exp(-0.5 * z * z) * 0.3989422804014327;
    const double c = std::exp(std::lgamma((nu + 1) / 2) - std::lgamma(nu / 2)) / std::sqrt((nu - 2) * 3.141592653589793);
    return c * std::pow(1 + z * z / (nu - 2), -(nu + 1) / 2);
}

// How far p lies outside [bid, ask]; negative below the bid, positive above the ask.
inline double miss(double p, double bid, double ask) { return p < bid ? p - bid : p > ask ? p - ask : 0; }

namespace detail {
struct Quote { double k, bid, ask, weight; bool two_sided; };

struct Fitter {
    const std::vector<Quote>& q;
    const FitOptions& o;

    double cost(double m, double s, double nu) const {
        double c = 0;
        for (auto& x : q) {
            const double p = shape_cdf((m - x.k) / s, nu), d = std::fabs(miss(p, x.bid, x.ask));
            c += x.weight * (d <= o.huber ? d * d : o.huber * (2 * d - o.huber));
            if (x.two_sided) { const double e = p - (x.bid + x.ask) / 2; c += x.weight * o.mid_pull * e * e; }
        }
        return c;
    }

    // Levenberg-Marquardt on (mean, log sd). Returns the cost, or NaN without convergence.
    double solve(double& m, double& s, double nu) const {
        const bool width = !(o.fixed_sd > 0);
        double ls = std::log(s), c = cost(m, s, nu), damp = 1e-3;
        for (int it = 0; it < 200; ++it) {
            s = std::exp(ls);
            double a = 0, b = 0, d = 0, g = 0, h = 0;  // normal matrix [a b; b d], gradient [g h]
            for (auto& x : q) {
                const double z = (m - x.k) / s, p = shape_cdf(z, nu), f = shape_pdf(z, nu);
                const double jm = f, jw = -z * f;  // per sd of mean, per unit of log sd
                const double r = miss(p, x.bid, x.ask);
                const double w = r == 0 ? 0 : x.weight * std::min(1.0, o.huber / std::fabs(r));
                double wt = w, wr = w * r;
                if (x.two_sided) { const double v = x.weight * o.mid_pull; wt += v; wr += v * (p - (x.bid + x.ask) / 2); }
                a += wt * jm * jm; b += wt * jm * jw; d += wt * jw * jw;
                g += wr * jm; h += wr * jw;
            }
            if (!(a > 0) || (width && !(d > 0))) return std::numeric_limits<double>::quiet_NaN();
            bool moved = false;
            double dm = 0, dw = 0;
            for (; damp < 1e12; damp *= 4) {
                const double A = a * (1 + damp), D = d * (1 + damp);
                if (width) {
                    const double det = A * D - b * b;
                    dm = -(D * g - b * h) / det;
                    dw = -(A * h - b * g) / det;
                } else { dm = -g / A; dw = 0; }
                dm = std::clamp(dm, -2.0, 2.0);
                dw = std::clamp(dw, -1.0, 1.0);
                const double m2 = m + dm * s, l2 = ls + dw, c2 = cost(m2, std::exp(l2), nu);
                if (c2 <= c) { m = m2; ls = l2; c = c2; moved = true; damp = std::max(damp / 10, 1e-12); break; }
            }
            s = std::exp(ls);
            // Steps this small are far below anything that matters (1e-7 of a standard deviation).
            if (!moved || std::fabs(dm) + std::fabs(dw) < 1e-7) return c;
        }
        return std::numeric_limits<double>::quiet_NaN();
    }
};
}  // namespace detail

// bid, ask: YES prices in dollars. A missing bid is 0 and a missing ask is 1.
inline MarketFit fit_market(const double* strike, const double* bid, const double* ask, std::size_t n, const FitOptions& o = {}) {
    if (!(o.nu > 2)) throw std::invalid_argument("nu must be above 2");
    if (o.fixed_sd < 0 || !(o.mid_pull > 0) || !(o.huber > 0) || !(o.min_spread > 0)) throw std::invalid_argument("bad fit options");
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), std::size_t{0});
    for (std::size_t i = 0; i < n; ++i)
        if (!std::isfinite(strike[i]) || !(bid[i] >= 0 && bid[i] <= 1) || !(ask[i] >= 0 && ask[i] <= 1))
            throw std::invalid_argument("strikes must be finite, and prices between 0 and 1");
    std::sort(order.begin(), order.end(), [&](auto a, auto b) { return strike[a] < strike[b]; });

    MarketFit r;
    std::vector<detail::Quote> q;
    double lowest_ask = 1;
    for (auto i : order) {
        lowest_ask = std::min(lowest_ask, ask[i]);
        if (bid[i] > lowest_ask) r.crossed = true;
        if (bid[i] > ask[i] || (bid[i] <= 0 && ask[i] >= 1)) continue;  // unusable
        const bool two = bid[i] > 0 && ask[i] < 1;
        q.push_back({strike[i], bid[i], ask[i], 1 / std::max(ask[i] - bid[i], o.min_spread), two});
        r.two_sided += two;
    }
    r.strikes = int(q.size());

    // Start from a straight-line fit of normal quantiles, using the informative strikes.
    std::vector<std::array<double, 3>> pts;  // strike, z, weight
    for (auto& x : q) {
        const double p = (x.bid + x.ask) / 2;
        if (!x.two_sided || p < 0.02 || p > 0.98) continue;
        double lo = -4, hi = 4;
        for (int k = 0; k < 40; ++k) { const double c = (lo + hi) / 2; (shape_cdf(c) < p ? lo : hi) = c; }
        const double f = shape_pdf(lo, std::numeric_limits<double>::infinity());
        pts.push_back({x.k, lo, f * f * x.weight});
    }
    const bool fixed = o.fixed_sd > 0;
    // Two strikes are the minimum for a center and a width; a tail needs more.
    if (pts.size() < (fixed ? 1u : o.fit_nu ? 4u : 2u)) return r;
    double sw = 0, sk = 0, sz = 0, skk = 0, skz = 0;
    for (auto& [k, z, w] : pts) { sw += w; sk += w * k; sz += w * z; }
    const double mk = sk / sw, mz = sz / sw;
    for (auto& [k, z, w] : pts) { skk += w * (k - mk) * (k - mk); skz += w * (k - mk) * (z - mz); }
    double sd = fixed ? o.fixed_sd : -skk / skz;
    if (!(sd > 0) || !std::isfinite(sd)) {
        if (!(pts.back()[0] > pts.front()[0])) return r;
        sd = pts.back()[0] - pts.front()[0];
    }
    double mean = mk + mz * sd;

    detail::Fitter fit{q, o};
    double nu = o.nu, cost = 0;
    if (!o.fit_nu) {
        cost = fit.solve(mean, sd, nu);
    } else {
        // Search over 1/nu: a coarse grid, then a golden-section refinement around the best.
        double bm = mean, bs = sd, bx = 0;
        cost = std::numeric_limits<double>::infinity();
        auto tryx = [&](double x) {
            double m = bm, s = bs;
            const double c = fit.solve(m, s, x > 0 ? 1 / x : std::numeric_limits<double>::infinity());
            if (c < cost) { cost = c; bm = m; bs = s; bx = x; }
            return std::isnan(c) ? std::numeric_limits<double>::infinity() : c;
        };
        const double top = 1.0 / 3, step = top / 8;
        for (int i = 0; i <= 8; ++i) tryx(i == 8 ? top : i * step);
        double lo = std::max(0.0, bx - step), hi = std::min(top, bx + step);
        const double g = 0.6180339887498949;
        double x1 = hi - g * (hi - lo), x2 = lo + g * (hi - lo), c1 = tryx(x1), c2 = tryx(x2);
        while (hi - lo > 1e-3) {
            if (c1 < c2) { hi = x2; x2 = x1; c2 = c1; x1 = hi - g * (hi - lo); c1 = tryx(x1); }
            else { lo = x1; x1 = x2; c1 = c2; x2 = lo + g * (hi - lo); c2 = tryx(x2); }
        }
        mean = bm; sd = bs;
        nu = bx > 0 ? 1 / bx : std::numeric_limits<double>::infinity();
    }
    if (!std::isfinite(cost) || !std::isfinite(mean) || !(sd > 0) || !std::isfinite(sd)) return r;
    r.ok = true;
    r.mean = mean; r.sd = sd; r.nu = nu; r.cost = cost;
    for (auto& x : q) {
        const double d = std::fabs(miss(shape_cdf((mean - x.k) / sd, nu), x.bid, x.ask));
        r.outside += d > 1e-9;
        r.max_miss = std::max(r.max_miss, d);
    }
    return r;
}

// Seconds of full-size BTC variance left in the settlement average. sd = spot * sqrt(variance
// per second * this), so it converts between a width and a volatility.
inline double effective_seconds(double tau, const Window& w = {}) {
    const double one = 1;
    const int seen = w.prints - prints_left(tau, w);
    const double s = settlement(1, tau, {&one, 1}, seen, seen, 0, w).sd;
    return s * s;
}

// The volatility, as variance per second, at which Layer 1 would have this width.
inline double implied_variance(double sd, double spot, double tau, double rel_err2 = 0, const Window& w = {}) {
    const double secs = effective_seconds(tau, w), rel = sd / spot;
    if (!(secs > 0)) return std::numeric_limits<double>::quiet_NaN();
    return std::max(0.0, rel * rel - rel_err2) / secs;
}

}  // namespace pricing
