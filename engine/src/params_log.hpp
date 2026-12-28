#pragma once
// The model's past forecasts, from publisher/forecast.R's log (forecast_log.csv), so a replay can price each moment
// with the forecast that was current then. Live, the engine reads forecast.json instead.
//   "made","event","close","left","center","center_source","variance","scale","nu","version","release"
// The log has no shape quantiles, which the engine doesn't need: p1 uses the shape's tails (nu) directly.
#include "forecast.hpp"
#include <string>
#include <vector>

class ParamsLog {
public:
    // False, with the reason in `error`, if the file can't be read or a row is malformed.
    bool load(const std::string& path, std::string& error);
    // The latest run made at or before `now_ms`; null if none. Whether it is still usable is the pricer's question.
    const Params* at(int64_t now_ms) const;
    size_t size() const { return runs_.size(); }

private:
    std::vector<Params> runs_;  // by time made
};

// One CSV line split into fields, with quotes removed ("a,b" stays one field; "" inside quotes is a quote).
std::vector<std::string> csv_fields(const std::string& line);
