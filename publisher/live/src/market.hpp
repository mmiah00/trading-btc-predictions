#pragma once
// What the publisher and the engine know about the market, from the recorder's lines:
//   kalshi_index_5hz   the index Kalshi relays, up to five times a second: the engine's center (as predict.R uses it)
//   kalshi_index       the same index once a second, stamped to the second: the engine's settlement prints
//   kraken_bbo, gemini_bbo, bitstamp_book   best bid and ask on three exchanges: the exchanges' price
// The public page shows only the exchanges' price, and views made from it (its forecast's center, settlement window,
// 24-hour line and change): the settlement index needs a licence to show (docs/APPROVALS.md). The engine keeps
// using the index.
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

    // The middle of the exchanges' prices: the median of the mids quoted within `max_age_ns` (30 seconds unless
    // given).
    std::optional<double> exchange_price(int64_t now_ns, int* venues = nullptr, int64_t max_age_ns = kQuoteFreshNs) const;
    int64_t newest_quote_ns() const;

    // The exchanges' price as the page's settlement prints: `sample` records it at each whole second (from quotes
    // within `max_age_ns`), and `exchange_window` sums the samples in the next settlement's window, as
    // `window_prints` does the index's.
    void sample(int64_t now_ms, int64_t max_age_ns);
    std::pair<double, int> exchange_window(int64_t now_ms) const;
    // The exchanges' price every 5 minutes over 24 hours (its first quote in each step), and its change over 24
    // hours in percent, as `history` and `change24h_pct` give the index's.
    std::vector<std::pair<int64_t, double>> exchange_history(int64_t now_ms) const;
    std::optional<double> exchange_change24h_pct(int64_t now_ms) const;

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
    std::map<int64_t, double> ex_prints_;  // second → the exchanges' price sampled then, the last few minutes
    std::map<int64_t, double> ex_steps_;   // 5-minute step → the exchanges' price at its first quote, the last 25 hours
};
