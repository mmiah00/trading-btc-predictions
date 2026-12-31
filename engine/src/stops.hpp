#pragma once
// E9-M's loss stops (plan Decisions 80 and 93; Section 12, "E9-M's budget"). Pure: the journal's orders and the results
// it has recorded go in, and out comes whether quoting may go on. QuoteLoop (quote_loop.hpp) looks up each market's
// result at Kalshi, records each event's realized result in the journal, and acts on the verdict.
//
//   daily pause  when the realized results of the events settling on one New York day add up to -$3 or worse, cancel
//                and quote nothing until the next New York day begins at midnight New York time, then go on by itself
//   total stop   when all realized results add up to -$10 or worse, cancel everything (the kill switch) and stop: the
//                live test has failed, and only the owner can restart it
//   waiting      an event with a fill whose result is still unknown `result_wait_s` after its close: no quotes until
//                it is known, since the stops can't be checked without it
//
// An event's day is the New York day of its settlement time, so the event settling at midnight opens the new day.
// Results are counted from the whole journal: the live test keeps a journal of its own, begun at its start, and the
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

struct StopSettings {
    int64_t day_pause_e6 = 3'000'000;     // $3 in one New York day pauses until the next (Decision 93)
    int64_t total_stop_e6 = 10'000'000;   // $10 in total ends the test (Decision 80)
    int64_t result_wait_s = 1800;         // a result still unknown this long after its event's close stops quotes
};

// The markets on which an event's orders have filled.
std::set<std::string> filled_tickers(const Orders& orders, const std::string& event);
// Events with a fill, settled by now_s, whose result isn't recorded yet, with their settlement times.
std::map<std::string, int64_t> unresolved(const Orders& orders, const std::map<std::string, EventResult>& results, int64_t now_s);
// Events the journal may forget at now_s: settled more than 10 minutes ago, every order on them ended, and, when
// keep_until_result is set, their result recorded if any of their orders filled (sync_orders forgets them).
std::vector<std::string> forgettable(const Orders& orders, const std::map<std::string, EventResult>& results, bool keep_until_result,
                                     int64_t now_s);
// An event's realized result from its filled orders, given each market's result (true when YES won). nullopt while a
// filled market's result is missing from yes_won. detail lists each order's part.
std::optional<EventResult> event_result(const Orders& orders, const std::string& event, const std::map<std::string, bool>& yes_won);

// New York day of a UTC second as yyyymmdd, and the next New York midnight after it, UTC seconds.
int64_t ny_day(int64_t utc_s);
int64_t next_ny_midnight(int64_t utc_s);

struct StopState {
    int64_t day_e6 = 0, total_e6 = 0;   // today's realized result (New York day) and the total
    bool paused = false, stopped = false;
    int64_t pause_until_s = 0;          // when paused: the next New York midnight
    std::string why;                    // what stops quotes, "" when nothing does
};
StopState stop_state(const std::map<std::string, EventResult>& results, const std::map<std::string, int64_t>& waiting, int64_t now_s,
                     const StopSettings& s = {});

// "$-3.12", "$+0.11": six-decimal money for the log, to the cent.
std::string signed_dollars(int64_t e6);
