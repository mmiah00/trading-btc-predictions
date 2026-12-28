#pragma once
// The messages the page receives, in the data contract's shapes (dashboard/src/data/schema.ts). The Worker checks
// each one again and drops any that fails, so these are built to pass rather than trusted to.
#include "forecast.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

std::string forecast_message(const Forecast& f);
std::string tick_message(int64_t now_ms, double price, std::optional<double> change24h_pct);
std::string history_message(int64_t now_ms, const std::vector<std::pair<int64_t, double>>& points);
// publisher/reports.R's signals.json, sent as it is. nullopt if it isn't one JSON object.
std::optional<std::string> signals_message(const std::string& file_text);
