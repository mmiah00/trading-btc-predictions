#pragma once
// The page's forecast, second by second, from the model's latest forecast (publisher/forecast.R, every 5 minutes)
// and the live index.
//
// R gives the variance of the log change from its moment to the settlement, the width correction and the shape's
// quantiles. Between R's runs the forecast is carried forward with the pricing core: a constant variance per second,
// chosen so the pricing core gives exactly R's variance at R's moment, and the settlement average of 60 prints
// (pricing_core/README.md). That keeps the forecast equal to paper trading's at each run, and makes it narrow
// correctly in the final minute as the prints that count arrive.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Params {
    int64_t made_ms = 0, close_ms = 0;
    double tau_s = 0;        // seconds before the close that `variance` covers
    double variance = 0;     // of the log change to the settlement
    double scale = 1, nu = 5;
    std::string version, status;  // status: "ok", or "release" in an hour with a scheduled release
    std::vector<double> z;   // the shape's quantiles at (i + 0.5) / 50
    std::vector<double> z_fan;  // at 0.05, 0.25, 0.75, 0.95
};

// Reads publisher/forecast.R's file. nullopt, with the reason in `error`, if it is missing or malformed.
std::optional<Params> load_params(const std::string& path, std::string& error);

struct Band {
    int64_t at_ms;
    double q05, q25, q75, q95;
};

struct Forecast {
    int64_t now_ms = 0, settles_ms = 0;
    double spot = 0;
    std::string engine = "off";  // ok, halted, off, settling (the page's engineStatus)
    std::string version;
    std::vector<double> quantiles;  // empty when there is nothing to publish
    std::vector<Band> fan;
};

constexpr int64_t kParamsFreshMs = 11 * 60'000;  // two runs missed and it stops

// Whether `p` can be used at `now_ms`: made by then and recent. Params made for the previous hour still carry their
// variance per second into the first minute of the next, until R's first run for it.
bool params_usable(const Params* p, int64_t now_ms);

// The settlement distribution at `now_ms` (any millisecond) around `center`, from usable params; nullopt otherwise.
// The page's forecast and the engine's strike probabilities both come from it. P(settlement > K) is
// pricing::shape_cdf((mean - K) / width, nu), as paper trading prices strikes (research/model/functions.R, decide()).
struct Distribution {
    int64_t settles_ms = 0;
    double tau_s = 0;      // seconds to the settlement
    double var_per_s = 0;  // R's variance carried forward: constant per second, exactly R's at R's moment
    double mean = 0, sd = 0;  // the pricing core's settlement average, before the width correction
    double width = 0;      // sd x scale: what the shape is applied to
    double nu = 5;
};
std::optional<Distribution> distribution(const Params* p, double center, int64_t now_ms, std::pair<double, int> prints);

// The forecast's state at `now_ms`: "off" without usable params, "settling" in the final minute, "halted" in an hour
// with a scheduled release (paper trading skips it), otherwise "ok".
std::string forecast_status(const Params* p, int64_t now_ms);

// The forecast at `now_ms` (a whole second) around `center`. `prints` are the sum and count of the settlement
// window's prints received so far. Without fresh params the forecast is "off", with no quantiles.
Forecast make_forecast(const Params* p, double center, int64_t now_ms, std::pair<double, int> prints);

// The next settlement after `now_ms`: the top of the next hour (an hour ahead exactly on the hour).
inline int64_t next_settlement(int64_t now_ms) { return (now_ms / 3'600'000 + 1) * 3'600'000; }
