#pragma once
// Exponentially weighted variance per second, the first volatility benchmark (Section 6.4).
#include <cmath>
#include <limits>
#include <stdexcept>

namespace pricing {

class EwmaVariance {
public:
    // half_life: seconds for an observation's weight to halve. max_gap: returns spanning more
    // seconds than this are skipped. min_weight: how warmed up the average must be, from 0 to 1.
    EwmaVariance(double half_life, double max_gap, double min_weight = 0.5)
        : half_life_(half_life), max_gap_(max_gap), min_weight_(min_weight) {
        if (!(half_life > 0) || !(max_gap > 0) || !(min_weight >= 0 && min_weight < 1))
            throw std::invalid_argument("bad EWMA settings");
    }

    // Prices must arrive in time order, sampled about once a minute.
    void update(double t, double price) {
        if (!(price > 0) || !std::isfinite(price) || !std::isfinite(t)) throw std::invalid_argument("bad price or time");
        if (started_) {
            const double dt = t - t_;
            if (!(dt > 0)) throw std::invalid_argument("times must increase");
            const double keep = std::exp2(-dt / half_life_);
            // Old data ages through a gap too, so a long gap forces a fresh warm-up.
            sum_ *= keep;
            weight_ *= keep;
            if (dt <= max_gap_) {
                const double r = std::log(price / price_);
                sum_ += (1 - keep) * r * r / dt;
                weight_ += 1 - keep;
            }
        }
        started_ = true;
        t_ = t;
        price_ = price;
    }

    bool ready() const { return weight_ > 0 && weight_ >= min_weight_; }
    // Variance per second, or NaN until warmed up.
    double variance() const { return ready() ? sum_ / weight_ : std::numeric_limits<double>::quiet_NaN(); }

private:
    double half_life_, max_gap_, min_weight_;
    double t_ = 0, price_ = 0, sum_ = 0, weight_ = 0;
    bool started_ = false;
};

inline constexpr double kSecondsPerYear = 365.0 * 86400.0;
inline double annual_vol(double var_per_sec) { return std::sqrt(var_per_sec * kSecondsPerYear); }

}  // namespace pricing
