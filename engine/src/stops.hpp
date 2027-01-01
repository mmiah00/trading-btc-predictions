#pragma once
// A strategy's loss stops (plan Decisions 80, 93 and 94; Section 12, "E9-M's budget"). Each strategy's stops count
// only its own results: E9-M's and E10-M's orders, fills, stops and results are their own (Decision 94). Pure: the journal's orders and the results
// it has recorded go in, and out comes whether quoting may go on. QuoteLoop (quote_loop.hpp) looks up each market's
// result at Kalshi, records each event's realized result in the journal, and acts on the verdict.
//
//   daily pause  when the realized results of the events settling on one New York day add up to -12% of the basis or
//                worse (-$3 at $25), cancel and quote nothing until the next New York day begins at midnight New York
//                time, then go on by itself
//   total stop   when all realized results add up to -40% of the basis or worse (-$10 at $25), cancel and stop: the
//                strategy's live test has failed, and only the owner can restart it
//   waiting      an event with a fill whose result is still unknown `result_wait_s` after its close: no quotes until
//                it is known, since the stops can't be checked without it
//
// An event's day is the New York day of its settlement time, so the event settling at midnight opens the new day.
// A strategy is the start of its orders' client IDs (strategy_of): "e9m", "e10m". Results are counted from the whole
// journal: the live test keeps a journal of its own, begun at its start, and the
// stops hold across restarts because the results are replayed from it.
//
// A result is the money the event's filled orders made at settlement: each filled contract pays $1 if the side it
// bought won, less its price and fees. The price is the order's limit price, which is what a resting post-only order
// fills at (it never takes).
#include "orders.hpp"
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

// One event's realized result, as recorded in the journal.
struct EventResult {
    int64_t close_s = 0;   // its settlement time, UTC seconds
    int64_t pnl_e6 = 0;    // dollars x 1,000,000
    std::string detail;    // how it was reached, for the log
};
// Realized results by event, then by strategy.
using Results = std::map<std::string, std::map<std::string, EventResult>>;
bool has_result(const Results& results, const std::string& event, const std::string& strategy);

// The loss stops are shares of the basis, the account's balance the test's sizing is taken from (plan Decision 95).
struct StopSettings {
    std::string strategy = "e9m";         // whose results count
    double day_pause_pct = 12;            // a New York day's realized loss that pauses until the next ($3 at $25, Decision 93)
    double total_stop_pct = 40;           // realized loss in total that ends the test ($10 at $25, Decision 80)
    int64_t basis_e6 = 0;                 // the basis, dollars x 1,000,000; until it is set, quotes stop
    int64_t result_wait_s = 1800;         // a result still unknown this long after its event's close stops quotes
    int64_t day_pause_e6() const { return int64_t(double(basis_e6) * day_pause_pct / 100.0); }
    int64_t total_stop_e6() const { return int64_t(double(basis_e6) * total_stop_pct / 100.0); }
};

// The markets on which an event's orders have filled, any strategy's.
std::set<std::string> filled_tickers(const Orders& orders, const std::string& event);
// The strategies whose orders filled on an event.
std::set<std::string> filled_strategies(const Orders& orders, const std::string& event);
// Events with a fill, settled by now_s, whose result isn't recorded yet, with their settlement times: for one strategy,
// or for any when `strategy` is "".
std::map<std::string, int64_t> unresolved(const Orders& orders, const Results& results, int64_t now_s, const std::string& strategy = "");
// Events the journal may forget at now_s: settled more than 10 minutes ago, every order on them ended, and, when
// keep_until_result is set, the result of each strategy that filled there recorded (sync_orders forgets them).
std::vector<std::string> forgettable(const Orders& orders, const Results& results, bool keep_until_result, int64_t now_s);
// An event's realized result from one strategy's filled orders (every order's when `strategy` is ""), given each
// market's result (true when YES won). nullopt while a filled market's result is missing from yes_won, or when nothing
// filled. detail lists each order's part.
std::optional<EventResult> event_result(const Orders& orders, const std::string& event, const std::map<std::string, bool>& yes_won,
                                        const std::string& strategy = "");

// New York day of a UTC second as yyyymmdd, and the next New York midnight after it, UTC seconds.
int64_t ny_day(int64_t utc_s);
int64_t next_ny_midnight(int64_t utc_s);

struct StopState {
    int64_t day_e6 = 0, total_e6 = 0;   // today's realized result (New York day) and the total
    bool paused = false, stopped = false;
    int64_t pause_until_s = 0;          // when paused: the next New York midnight
    std::string why;                    // what stops quotes, "" when nothing does
};
// The stops of the strategy in `s`, from its results; `waiting` is its unresolved events (unresolved(..., s.strategy)).
StopState stop_state(const Results& results, const std::map<std::string, int64_t>& waiting, int64_t now_s, const StopSettings& s = {});

// "$-3.12", "$+0.11": six-decimal money for the log, to the cent.
std::string signed_dollars(int64_t e6);
