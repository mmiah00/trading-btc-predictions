#pragma once
// The maker rules' shadow phase (plan Section 13, "E9-M" and "E10-M", phase 1): a quoting rule (maker.hpp) run on
// recorded data, with no orders. Not pass or fail: it tests the code and bounds the fill rate before any money is at
// risk.
//
// A hypothetical order goes live `latency` after the decision to place it, and stays live `latency` after the
// decision to cancel it, so trades during a cancel's flight still fill it (often the costly fills). Only trades whose
// taker bought YES can fill a resting YES ask, and only trades whose taker sold YES (bought NO) a resting YES bid. Two
// assumptions bracket the truth:
//   generous  any such trade at our price or better for the taker's other side (at or above an ask, at or below a
//             bid) fills us
//   strict    we wait behind everything showing at our price when we joined, and cancels never shorten that queue:
//             a trade at our price fills us only once what traded there since we joined exceeds the queue. A trade
//             through our price fills us at once under both, since our level was empty then and we'd have been alone
//             at the front.
// At most one order filled per event (Section 12): after a fill the event takes no more quotes. Each fill is marked to
// p1 at the fill and 10, 60 and 300 seconds later (Section 11, "Markout scoring"), and to Kalshi's result. A rule that
// gives way to another (E10-M to E9-M) is told the markets the other holds at each decision (ShadowQuoter::held).
#include "maker.hpp"
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A trade from Kalshi's trade channel (the recorder's kalshi_trade stream).
struct Trade {
    std::string ticker;
    int64_t yes_e4 = 0;     // the YES price it traded at
    int64_t count_e2 = 0;   // contracts, in hundredths
    bool taker_yes = false; // the taker bought YES, taking resting YES asks
    int64_t ts_ms = 0;      // Kalshi's time of the trade
};
std::optional<Trade> parse_trade(std::string_view line);

// Kalshi's result for one market, from a "determined" lifecycle message: the ticker, and true if YES won.
std::optional<std::pair<std::string, bool>> parse_result(std::string_view line);

enum class FillModel { generous, strict };
const char* model_name(FillModel m);

struct ShadowSettings {
    MakerSettings rule;
    double tick_s = 0.2;        // time between decisions
    double trade_wait_s = 0.5;  // after a cancel lands, how long to wait for trades from before it to arrive
    // Columns E9-M's files predate: each order's side, and each event's seconds with a strike in the price range.
    // E10-M's files have them; E9-M's keep the columns they began with.
    bool more_columns = false;
};

// The quoted strike at one moment.
struct Mark {
    double p1 = std::numeric_limits<double>::quiet_NaN();
    double center = std::numeric_limits<double>::quiet_NaN();
    int64_t bid_e4 = -1, ask_e4 = -1;
    bool set = false;
};

struct ShadowOrder {
    int id = 0;
    std::string ticker;
    double strike = 0;
    Buy side = Buy::No;                    // No: a resting YES ask; Yes: a resting YES bid
    int64_t price_e4 = 0;                  // our YES price: the best ask (or bid) when we joined
    int64_t ahead_e2 = 0;                  // showing at that price when we joined: the strict model's queue
    int64_t decided_ms = 0, live_ms = 0;
    double p1 = 0, delay_s = 0, mean = 0, width = 0, center = 0, tau_s = 0;
    Margin margin;
    int64_t cancel_ms = -1;                // when the cancel was decided; -1 if never
    int64_t dead_ms = std::numeric_limits<int64_t>::max();  // when the cancel lands
    std::string cancel_reason;
    int trades_at = 0, trades_through = 0; // trades on our side that reached us while live
    int64_t volume_at_e2 = 0;
    int64_t fill_ms = -1;
    Mark before_fill, after_fill;          // the last decision before the fill, and the first after
    Mark after[3];                         // 10, 60 and 300 seconds after the fill
    int result = -1;                       // Kalshi's result for the strike: 1 YES, 0 NO, -1 unknown
};

struct TradeSeen {
    int order = 0;
    Trade trade;
    bool through = false;        // through our price: above an ask, below a bid
    int64_t volume_at_e2 = 0;    // traded at our price since we joined, this trade included
    bool filled = false;
};

struct EventSummary {
    std::string event;
    int64_t settles_ms = 0;
    int ticks_window = 0;                 // decisions inside the quoting window
    int ticks_open = 0;                   // ...where quoting was allowed
    int ticks_in_range = 0;               // ...and some strike's price was in the rule's range, margin aside
    int ticks_candidate = 0;              // ...and some strike qualified, margin included
    std::map<std::string, int> blocked;   // why quoting wasn't allowed, in decisions
    int quotes = 0;
    int64_t fill_ms = -1;
};

class ShadowQuoter {
public:
    ShadowQuoter(FillModel model, const ShadowSettings& settings, int64_t settles_ms);

    // A trade, in the order received. Decisions and trades must be fed in time order.
    void trade(const Trade& t);
    // A decision moment: snapshots of the event settling at settles_ms. `taken`: markets held by a rule this one gives
    // way to; a live order on one is canceled, and none is chosen.
    void tick(const Snapshot& s, const std::set<std::string>* taken = nullptr);
    // The markets this quoter holds now: its live order's (canceled but not yet landed included) and its fill's.
    std::set<std::string> held() const;
    // The end of the event: closes any order still open and adds Kalshi's results (ticker -> YES won).
    void finish(const std::map<std::string, bool>& results);

    FillModel model() const { return model_; }
    const ShadowSettings& settings() const { return set_; }
    const std::vector<ShadowOrder>& orders() const { return orders_; }
    const std::vector<TradeSeen>& trades() const { return trades_; }
    const EventSummary& summary() const { return summary_; }

private:
    ShadowOrder* filled();

    FillModel model_;
    ShadowSettings set_;
    std::vector<ShadowOrder> orders_;      // finished orders, and the filled one
    std::optional<ShadowOrder> live_;      // resting, or canceled but not yet landed
    std::vector<TradeSeen> trades_;
    EventSummary summary_;
    Mark last_;                            // the live order's strike at the last decision
    int next_id_ = 1;
    int filled_ = -1;                      // index into orders_
};

// CSV files for research/maker/shadow_report.R: one row per order, per trade on its side that reached an order, and
// per event, each tagged with the fill model. Times are Unix milliseconds, prices cents, sizes contracts. A rule that
// With more_columns (E10-M's files), an order's row ends with the side it buys ("no" for a YES ask, "yes" for a YES
// bid), and an event's with the seconds some strike was in the price range: less the seconds with a candidate, that is
// how long the p1 margin alone stopped a quote.
extern const char* const kOrdersHeader;
extern const char* const kOrdersHeaderMore;
extern const char* const kTradesHeader;
extern const char* const kEventsHeader;
extern const char* const kEventsHeaderMore;
const char* orders_header(const ShadowSettings& s);
const char* events_header(const ShadowSettings& s);
std::string order_rows(const ShadowQuoter& q);
std::string trade_rows(const ShadowQuoter& q);
std::string event_row(const ShadowQuoter& q);
