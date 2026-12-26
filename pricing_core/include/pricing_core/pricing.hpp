#pragma once
// Layer 1 pricing (COMPLETE-PLAN.md, Section 6.2): the distribution of a KXBTCD settlement
// average, and P(settlement > strike). Shared by the live engine and, through Rcpp, by R.
//
// Time is measured backwards from the close T. "Second u" is the one-second step ending at
// T - u, so u = 0 is the last second before the close.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>

namespace pricing {

struct Window {
    int prints = 60;
    // Seconds between the last averaged print and the close. 0 averages T-59 ... T, as the
    // plan assumed; 1 averages T-60 ... T-1, which matched the first settlement checked.
    int last_print_offset = 1;
};

// Forecast variance of one-second log returns, by minute before the close: v[0] covers the
// final minute, v[1] the one before, and so on. The last value extends further back.
struct VarianceCurve {
    const double* v;
    std::size_t n;
    double at_minute(long j) const { return v[std::min<std::size_t>(std::size_t(j), n - 1)]; }
};

struct Settlement {
    double mean;
    double sd;
    int prints_left;  // prints not yet published at this moment
};

// Prints still to come with `tau` seconds left. A print stamped exactly now counts as published.
inline int prints_left(double tau, const Window& w) {
    return int(std::clamp(std::ceil(tau) - w.last_print_offset, 0.0, double(w.prints)));
}

// spot:     best estimate of the index now
// tau:      seconds to the close; may be fractional
// sum_obs, n_obs: window prints received so far. Published prints that have not arrived
//           (n_obs lower than expected) are filled in with spot.
// rel_err2: relative variance of our index source against the true index (e^2 in the plan)
inline Settlement settlement(double spot, double tau, VarianceCurve var, double sum_obs = 0, int n_obs = 0,
                             double rel_err2 = 0, const Window& w = {}) {
    if (!(spot > 0) || !std::isfinite(spot)) throw std::invalid_argument("spot must be positive");
    if (!(tau >= 0) || tau > 366 * 86400.0) throw std::invalid_argument("tau must be between 0 and one year");
    if (var.n == 0) throw std::invalid_argument("variance is missing");
    for (std::size_t i = 0; i < var.n; ++i)
        if (!(var.v[i] >= 0) || !std::isfinite(var.v[i])) throw std::invalid_argument("variance must be zero or more");
    if (!(rel_err2 >= 0) || !std::isfinite(rel_err2)) throw std::invalid_argument("rel_err2 must be zero or more");
    if (w.prints < 1 || w.last_print_offset < 0) throw std::invalid_argument("bad window");
    const int left = prints_left(tau, w);
    if (n_obs < 0 || n_obs > w.prints - left) throw std::invalid_argument("n_obs exceeds the prints published by now");
    if (n_obs == 0 ? sum_obs != 0 : !(sum_obs > 0 && std::isfinite(sum_obs))) throw std::invalid_argument("sum_obs does not fit n_obs");

    // A move during second u shifts every print from u onwards: n_u of them, a share n_u / w
    // of the average. The current second may be partly over, so it counts for `first`.
    const long top = long(std::ceil(tau)) - 1;  // current second
    const double first = tau - double(top);
    const long inside = long(w.last_print_offset) + w.prints - 1;  // seconds beyond this move the whole average
    double sum = 0;
    for (long u = w.last_print_offset; u <= std::min(top, inside - 1); ++u) {
        const double share = double(u - w.last_print_offset + 1) / w.prints;
        sum += var.at_minute(u / 60) * share * share * (u == top ? first : 1.0);
    }
    for (long u = inside; u <= top;) {  // whole-average seconds, one minute at a time
        const long end = std::min(top, u / 60 * 60 + 59);
        const double secs = double(end - u) + (end == top ? first : 1.0);
        sum += var.at_minute(u / 60) * secs;
        u = end + 1;
    }
    Settlement s;
    s.prints_left = left;
    s.mean = (sum_obs + double(w.prints - n_obs) * spot) / w.prints;
    s.sd = spot * std::sqrt(sum + rel_err2);
    return s;
}

// ---- Shape: standardized distributions with mean 0 and variance 1 ----

namespace detail {
// Regularized incomplete beta I_x(a, b), by continued fraction (Lentz's method).
inline double inc_beta(double a, double b, double x, double y) {  // y = 1 - x, passed to keep precision
    if (x <= 0) return 0;
    if (y <= 0) return 1;
    if (x > (a + 1) / (a + b + 2)) return 1 - inc_beta(b, a, y, x);
    const double front = std::exp(std::lgamma(a + b) - std::lgamma(a) - std::lgamma(b) + a * std::log(x) + b * std::log(y)) / a;
    const double tiny = 1e-300;
    double c = 1, d = 1 - (a + b) * x / (a + 1);
    if (std::fabs(d) < tiny) d = tiny;
    d = 1 / d;
    double h = d;
    for (int m = 1; m < 1000; ++m) {
        for (int odd = 0; odd < 2; ++odd) {
            const double k = odd ? -(a + m) * (a + b + m) * x / ((a + 2 * m) * (a + 2 * m + 1))
                                 : m * (b - m) * x / ((a + 2 * m - 1) * (a + 2 * m));
            d = 1 + k * d;
            c = 1 + k / c;
            if (std::fabs(d) < tiny) d = tiny;
            if (std::fabs(c) < tiny) c = tiny;
            d = 1 / d;
            h *= d * c;
            if (odd && std::fabs(d * c - 1) < 1e-15) return front * h;
        }
    }
    return front * h;
}
}  // namespace detail

// P(Z <= z). nu = infinity gives the normal; otherwise a Student-t rescaled to unit variance.
inline double shape_cdf(double z, double nu = std::numeric_limits<double>::infinity()) {
    if (std::isnan(z)) return z;
    if (std::isinf(nu) && nu > 0) return 0.5 * std::erfc(-z / std::sqrt(2.0));
    if (!(nu > 2)) throw std::invalid_argument("nu must be above 2, or the variance is infinite");
    if (std::isinf(z)) return z > 0 ? 1 : 0;
    const double t2 = z * z * nu / (nu - 2);
    const double tail = 0.5 * detail::inc_beta(nu / 2, 0.5, nu / (nu + t2), t2 / (nu + t2));
    return z < 0 ? tail : 1 - tail;
}

// Distance from the strike in standard deviations; positive when the strike is below the mean.
inline double z_score(const Settlement& s, double strike) {
    const double d = s.mean - strike;
    if (s.sd > 0) return d / s.sd;
    return d > 0 ? std::numeric_limits<double>::infinity() : -std::numeric_limits<double>::infinity();
}

// P(settlement > strike). With nothing left to happen, this is exactly 0 or 1.
inline double prob_above(const Settlement& s, double strike, double nu = std::numeric_limits<double>::infinity()) {
    return shape_cdf(z_score(s, strike), nu);
}

}  // namespace pricing
