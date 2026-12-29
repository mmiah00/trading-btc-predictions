#pragma once
// Fair value for every strike of the event settling next (plan Decision 84): p1, the model's own probability that the
// settlement average ends above each strike. It never sees Kalshi's prices (Decision 78); the quotes are carried
// alongside only to be logged.
//
// The distribution is the dashboard publisher's (publisher/live/src/forecast.hpp, linked, not read from the
// publisher): R's variance from publisher/forecast.R, carried forward each second with the pricing core, around the
// index Kalshi relays. At R's moment it equals paper trading's center and width, so p1 is predict.R's model_yes.
// Pricing is cheap (microseconds a strike), so callers can price on every index change as well as each second.
#include "forecast.hpp"
#include "kalshi_book.hpp"
#include "market.hpp"
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr int64_t kIndexMaxAgeMs = 10'000;  // as predict.R and the publisher: an older index isn't used

struct StrikeValue {
    const MarketInfo* market = nullptr;
    double p1 = 0;                 // NaN when there is no distribution
    std::optional<BookQuote> quote;    // nullopt when the book isn't trusted
};

struct Snapshot {
    int64_t at_ms = 0, settles_ms = 0;
    std::string event;                 // empty when the market list has nothing settling then
    std::string status = "off", why;   // ok, settling, halted or off; `why` says what stops it being ok
    std::optional<double> center;      // the relayed index, if fresh
    int64_t center_age_ms = -1;        // -1: none received
    std::pair<double, int> prints{0, 0};  // the settlement window's prints so far: sum and count
    const Params* params = nullptr;    // the forecast used, if it was usable
    std::optional<Distribution> dist;
    std::vector<StrikeValue> strikes;  // every market of the event, by strike
    int books_trusted = 0;
    int64_t book_age_ms = -1;          // since the newest book message, any market
};

// Everything known at `now_ms`: the index and prints in `market`, the books, and the latest forecast (may be null).
Snapshot price(int64_t now_ms, const Market& market, const KalshiBooks& books, const Params* params);

// Whether a strike goes on the tape: the model or the market thinks it is still open. A strike that both call decided
// (p1 outside 0.1% to 99.9%, and quotes only at the 1¢ or 99¢ extremes, or none) is left out, which keeps an hour's
// tape to a few dozen strikes of its 188.
bool worth_logging(const StrikeValue& s);
