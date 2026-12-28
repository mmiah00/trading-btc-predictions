#include "forecast.hpp"
#include "util.hpp"
#include <pricing_core/pricing.hpp>
#include <simdjson.h>
#include <cmath>

namespace oj = simdjson::ondemand;

std::optional<Params> load_params(const std::string& path, std::string& error) {
    simdjson::padded_string text;
    if (simdjson::padded_string::load(path).get(text)) {
        error = "can't read " + path;
        return std::nullopt;
    }
    oj::parser parser;
    oj::document doc;
    Params p;
    std::string_view made, close, version, status;
    auto numbers = [&](std::string_view field, std::vector<double>& out) {
        oj::array a;
        if (doc[field].get_array().get(a)) return false;
        for (auto x : a) {
            double v;
            if (x.get_double().get(v)) return false;
            out.push_back(v);
        }
        return true;
    };
    if (parser.iterate(text).get(doc) || doc["made"].get_string().get(made) || doc["close"].get_string().get(close) ||
        doc["tau"].get_double().get(p.tau_s) || doc["variance"].get_double().get(p.variance) ||
        doc["scale"].get_double().get(p.scale) || doc["nu"].get_double().get(p.nu) ||
        doc["modelVersion"].get_string().get(version) || doc["status"].get_string().get(status) || !numbers("z", p.z) ||
        !numbers("zFan", p.z_fan)) {
        error = path + " is not a forecast";
        return std::nullopt;
    }
    p.made_ms = parse_iso(std::string(made));
    p.close_ms = parse_iso(std::string(close));
    p.version = version;
    p.status = status;
    if (p.made_ms < 0 || p.close_ms <= p.made_ms || !(p.tau_s >= 60) || !(p.variance > 0) || !(p.scale > 0) || !(p.nu > 2) ||
        p.z.size() != 50 || p.z_fan.size() != 4) {
        error = path + " has values out of range";
        return std::nullopt;
    }
    for (size_t i = 1; i < p.z.size(); ++i)
        if (!(p.z[i] > p.z[i - 1])) { error = path + ": z must rise"; return std::nullopt; }
    for (size_t i = 1; i < p.z_fan.size(); ++i)
        if (!(p.z_fan[i] > p.z_fan[i - 1])) { error = path + ": zFan must rise"; return std::nullopt; }
    return p;
}

namespace {
// Variance of the settlement average, per unit of variance per second, with `tau` seconds left and nothing observed.
double unit_variance(double tau) {
    const double one = 1.0;
    const auto s = pricing::settlement(1.0, tau, {&one, 1});
    return s.sd * s.sd;
}
double round_cents(double x) { return std::round(x * 100) / 100; }
}  // namespace

Forecast make_forecast(const Params* p, double center, int64_t now_ms, std::pair<double, int> prints) {
    Forecast f;
    f.now_ms = now_ms;
    f.settles_ms = next_settlement(now_ms);
    f.spot = round_cents(center);
    const double tau = double(f.settles_ms - now_ms) / 1000;
    // Usable: made by now and recent. One made for the previous hour still carries its variance per second into the
    // first minute of the next, until R's first run for it.
    const bool usable = p && p->made_ms <= now_ms && now_ms - p->made_ms <= kParamsFreshMs && p->close_ms <= f.settles_ms;
    if (!usable) return f;  // "off": the model has no forecast now
    f.version = p->version;

    const double v = p->variance / unit_variance(p->tau_s);  // per second, so the pricing core gives R's variance at R's moment
    // The settlement window's prints published by now; any that haven't arrived are filled in with the center.
    pricing::Window w;
    const int published = w.prints - pricing::prints_left(tau, w);
    auto [sum, n] = prints;
    if (n > published || n < 0 || (n > 0 && !(sum > 0))) sum = 0, n = 0;  // a clock disagreement; don't trust them
    const auto s = pricing::settlement(center, tau, {&v, 1}, sum, n, 0.0, w);
    const double width = s.sd * p->scale;
    for (double z : p->z) f.quantiles.push_back(round_cents(s.mean + width * z));

    // The fan: the index each minute from now (no averaging), then the settlement itself.
    auto band = [&](int64_t at, double mean, double sd) {
        const auto& z = p->z_fan;
        return Band{at, round_cents(mean + z[0] * sd), round_cents(mean + z[1] * sd), round_cents(mean + z[2] * sd),
                    round_cents(mean + z[3] * sd)};
    };
    for (int64_t t = now_ms; t < f.settles_ms; t += 60'000)
        f.fan.push_back(band(t, center, center * std::sqrt(v * double(t - now_ms) / 1000) * p->scale));
    f.fan.push_back(band(f.settles_ms, s.mean, width));

    if (tau <= 60) f.engine = "settling";
    else if (p->status == "release" && p->close_ms == f.settles_ms) f.engine = "halted";  // paper trading skips this hour
    else f.engine = "ok";
    return f;
}
