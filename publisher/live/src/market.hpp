#pragma once
// What the publisher knows about the market, from the recorder's lines:
//   kalshi_index_5hz   the index Kalshi relays, up to five times a second: the forecast's center (as predict.R uses it)
//   kalshi_index       the same index once a second, stamped to the second: the settlement prints, the 24-hour
//                      history and the 24-hour change
//   kraken_bbo, gemini_bbo, bitstamp_book   best bid and ask on three exchanges: the page's headline price
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

enum class Venue { Kraken, Gemini, Bitstamp };

class Market {
public:
    static constexpr int64_t kStepMs = 5 * 60'000;        // history resolution
    static constexpr int64_t kKeepMs = 25 * 3'600'000;    // history kept
    static constexpr int64_t kQuoteFreshNs = 30'000'000'000;

    void index5(int64_t recv_ns, std::string_view line);
    void index1(int64_t recv_ns, std::string_view line);
    void quote(Venue v, int64_t recv_ns, std::string_view line);

    // The newest relayed index value, if it arrived within `max_age_ns` of `now_ns`.
    std::optional<double> center(int64_t now_ns, int64_t max_age_ns) const;
    int64_t center_recv_ns() const { return center_ns_; }

    // The middle of the exchanges' prices: the median of the mids quoted in the last 30 seconds.
    std::optional<double> exchange_price(int64_t now_ns, int* venues = nullptr) const;

    // Index prints stamped from `first_ms` to `last_ms`, both whole seconds: their sum and count.
    std::pair<double, int> prints(int64_t first_ms, int64_t last_ms) const;

    // The settlement window's prints received by `now_ms`, for the next settlement: those stamped T-60 to T-1
    // (pricing_core/README.md), as far as now. {0, 0} before the window opens.
    std::pair<double, int> window_prints(int64_t now_ms) const;

    // One point every 5 minutes over the 24 hours before `now_ms`: the first print at or after each step.
    std::vector<std::pair<int64_t, double>> history(int64_t now_ms) const;

    // The index's change over 24 hours, in percent: the newest print against the step 24 hours earlier.
    std::optional<double> change24h_pct(int64_t now_ms) const;

private:
    double center_ = 0;
    int64_t center_ns_ = 0;
    std::map<int64_t, double> prints_;  // second → value, the last few minutes
    std::map<int64_t, double> steps_;   // 5-minute step → first print in it, the last 25 hours
    int64_t last_print_ms_ = 0;
    double last_print_ = 0;
    std::array<std::pair<double, int64_t>, 3> mids_{};  // value, received
};
