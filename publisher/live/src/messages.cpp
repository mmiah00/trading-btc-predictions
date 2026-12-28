#include "messages.hpp"
#include "util.hpp"
#include <simdjson.h>

namespace {
std::string base(int64_t now_ms) { return "\"schemaVersion\":1,\"generatedAt\":\"" + iso(now_ms) + "\",\"isSample\":false"; }

// The model version is ours ("6"), but escape it anyway.
std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out + "\"";
}
}  // namespace

std::string forecast_message(const Forecast& f) {
    std::string m = "{\"type\":\"forecast\",\"data\":{" + base(f.now_ms) + ",\"settlesAt\":\"" + iso(f.settles_ms) +
                    "\",\"modelVersion\":" + quoted(f.version.empty() ? "none" : f.version) + ",\"engineStatus\":\"" + f.engine +
                    "\",\"spot\":" + cents(f.spot) + ",\"quantiles\":";
    if (f.quantiles.empty()) {
        m += "null";
    } else {
        m += "[";
        for (size_t i = 0; i < f.quantiles.size(); ++i) m += (i ? "," : "") + cents(f.quantiles[i]);
        m += "]";
    }
    m += ",\"fan\":[";
    for (size_t i = 0; i < f.fan.size(); ++i) {
        const auto& b = f.fan[i];
        m += std::string(i ? "," : "") + "{\"at\":\"" + iso(b.at_ms) + "\",\"q05\":" + cents(b.q05) + ",\"q25\":" + cents(b.q25) +
             ",\"q75\":" + cents(b.q75) + ",\"q95\":" + cents(b.q95) + "}";
    }
    return m + "]}}";
}

std::string tick_message(int64_t now_ms, double price, std::optional<double> change) {
    char pct[32] = "null";
    if (change && std::isfinite(*change)) std::snprintf(pct, sizeof pct, "%.2f", std::round(*change * 100) / 100);
    return "{\"type\":\"tick\",\"data\":{\"at\":\"" + iso(now_ms) + "\",\"price\":" + cents(price) + ",\"change24hPct\":" + pct + "}}";
}

std::string history_message(int64_t now_ms, const std::vector<std::pair<int64_t, double>>& points) {
    std::string m = "{\"type\":\"history\",\"data\":{" + base(now_ms) + ",\"points\":[";
    for (size_t i = 0; i < points.size(); ++i) m += std::string(i ? "," : "") + "[\"" + iso(points[i].first) + "\"," + cents(points[i].second) + "]";
    return m + "]}}";
}

std::optional<std::string> signals_message(const std::string& text) {
    simdjson::dom::parser parser;
    simdjson::dom::object o;
    if (parser.parse(text).get(o)) return std::nullopt;
    // Re-serialized from the parsed copy: one line, and exactly one JSON object.
    return "{\"type\":\"signals\",\"data\":" + simdjson::minify(o) + "}";
}
