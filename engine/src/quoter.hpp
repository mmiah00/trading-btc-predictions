#pragma once
// A maker rule with real orders (plan Section 13, "E9-M" and "E10-M"): the quoting rule (maker.hpp) turned into order
// decisions. Pure: it looks at the pricing Snapshot, the journal's orders and what the outside world allows, and says
// what to do next; QuoteLoop (quote_loop.hpp) sends it. One Quoter per strategy, each touching only the orders whose
// client IDs begin with its prefix. It is asked again only once its previous request has finished, so a strategy never
// has more than one request in flight.
//
// Per event: at most one order resting or in flight, and none after a fill. Its size is as many whole contracts as the
// event's share of the basis buys at its price, counted as the risk gate counts money at risk (plan Decision 95: 4% of
// the account's balance at the test's start; one contract at $25). What is left of a partly filled order keeps resting
// under the same cancel rules.
// A resting order is canceled as soon as the strategy's loss stops (stops.hpp), the rule (cancel_reason), the schedule,
// an exchange pause, the feed or the account says so, or a strategy it gives way to holds the strike (E10-M never
// quotes a strike E9-M holds). Its expiry, 60 seconds ahead and never past the rule's cutoff, is renewed by an
// expiry-only amend, which keeps its place in the queue: if the engine dies, Kalshi drops the order within a minute.
// An order that is sent, unanswered or being canceled is waited on, since it might have filled. After an order ends
// unfilled the next waits `retry_ms`, and an event takes at most `max_orders`.
//
// Not applied yet, as in maker.hpp: E1's index-move threshold and maximum quote age (Decision 82).
#include "maker.hpp"
#include "orders.hpp"
#include "schedule.hpp"
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct QuoteSettings {
    std::string name = "E9-M";          // for the log
    MakerSettings rule;
    double tick_s = 0.2;                // time between decisions (the data delay counts it)
    int64_t expiry_s = 60;              // a resting order lapses this long after it was placed or last renewed
    int64_t renew_s = 30;               // renew once this little is left
    int64_t renew_retry_ms = 5000;      // after a renewal that failed
    int64_t retry_ms = 2000;            // after an order ends unfilled, before the next one in the same event
    int64_t recancel_ms = 5000;         // a cancel Kalshi hasn't confirmed by then is sent again
    int max_orders = 40;                // orders one event may take
    int64_t max_book_age_ms = 60'000;   // no book message from any market for this long: the feed has stalled
    // A daily pause in New York time, seconds after midnight [start, end), with `pause_margin_s` either side. The
    // demo exchange pauses every day from 07:45 to 08:00; production only on Thursdays (Schedule::thursday_pause).
    std::optional<std::pair<int, int>> daily_pause;
    int pause_margin_s = 60;
    std::string prefix = "e9m";         // our client order IDs begin with it, then "-"
    int64_t max_contracts = 100;        // a guard against a wrong balance reading (as risk.hpp's max_order_e2)
    std::vector<std::string> give_way_to;   // prefixes of strategies whose strikes this one never quotes
};

// E9-M's and E10-M's settings, as registered.
QuoteSettings e9m_settings();
QuoteSettings e10m_settings();

// What the outside world allows at this moment.
struct QuoteGate {
    bool account_ready = false;   // Account::ready(): connected, checked, nothing unexplained, not halted
    bool feed_connected = false;  // the market feed's WebSocket
    bool trading_active = false;  // Kalshi's exchange status, read recently
    std::string stop;             // the strategy's loss stops (stops.hpp): what stops quotes, "" when nothing does
    int64_t event_budget_cents = 0;   // most one event's order may put at risk: the event's share of the basis (risk.hpp)
    std::set<std::string> taken{};  // markets of this event held by strategies this one gives way to
    std::string taken_by{};         // their names, for the log
};

// The most whole contracts at price_e4 (the price we pay) whose money at risk, counted as the risk gate counts it,
// fits in budget_cents; at most max_contracts.
int64_t contracts_within(int64_t budget_cents, int64_t price_e4, int64_t max_contracts);

struct QuoteAction {
    enum Kind { None, Place, Cancel, Renew } kind = None;
    Intent intent;           // Place: the order, to journal and then send
    std::string cid;         // Cancel and Renew: our order
    int64_t expire_s = 0;    // Renew: the new expiry
    std::string why;         // Cancel: the reason. None: what stops a quote, or "" when an order rests and all is well
    std::optional<Candidate> candidate;   // Place: what the rule saw
    std::string ticker;      // the order's market, the side it buys and its YES price (for the log)
    Buy side = Buy::No;
    int64_t price_e4 = 0;
    double delay_s = 0;      // the data delay the rule allowed for
};
const char* action_name(QuoteAction::Kind k);

// A line for the quote log about one of our orders: what happened to it, with the quoted strike as the engine priced
// it then. Marks at 10, 60 and 300 seconds after a fill give its markouts (plan Section 11, "Markout scoring").
struct QuoteNote {
    int64_t ms = 0;
    std::string event, cid, ticker, what;   // what: resting, filled, canceled, rejected, missing, mark10, mark60, mark300
    int64_t price_e4 = 0;                   // our YES price (-1 for a line about no order)
    std::optional<Buy> side;                // the side our order buys
    double p1 = 0, center = 0;              // NaN when unknown
    int64_t bid_e4 = -1, ask_e4 = -1;
    std::string detail;
};

class Quoter {
public:
    Quoter(QuoteSettings s, Schedule schedule) : set_(std::move(s)), sched_(std::move(schedule)) {}

    QuoteAction decide(const Snapshot& s, const Orders& orders, const QuoteGate& g, int64_t now_ms);

    // What QuoteLoop reports back.
    void renewed(const std::string& cid, int64_t expire_s) { expiry_[cid] = expire_s; }
    void renew_failed(const std::string& cid, int64_t now_ms) { renew_wait_[cid] = now_ms + set_.renew_retry_ms; }
    void hold(const std::string& event, int64_t until_ms, const std::string& why) { hold_[event] = {until_ms, why}; }

    // Changes to our orders since the last call, and markouts that have come due.
    std::vector<QuoteNote> notes(const Snapshot& s, const Orders& orders, int64_t now_ms);

    bool ours(const Order& o) const { return o.intent.client_id.rfind(set_.prefix + "-", 0) == 0; }
    int64_t expiry(const Order& o) const;   // its current expiry, UTC seconds
    const QuoteSettings& settings() const { return set_; }

private:
    std::string blocked(const Snapshot& s, const QuoteGate& g, int64_t now_ms) const;
    bool in_daily_pause(int64_t now_s) const;

    QuoteSettings set_;
    Schedule sched_;
    std::map<std::string, int64_t> expiry_, renew_wait_;               // by client ID
    std::map<std::string, std::pair<int64_t, std::string>> hold_;     // by event: no new order before this
    std::map<std::string, std::string> seen_;                          // by client ID: the last state noted
    struct Fill { std::string event, ticker; Buy side = Buy::No; int64_t price_e4 = 0, ms = 0; int marks = 0; };
    std::map<std::string, Fill> fills_;                                // by client ID, until its last mark
    std::set<std::string> filled_;                                     // fills already noted
    bool primed_ = false;   // the first notes() only learns what the journal already had
    uint64_t seq_ = 0;
};

// The quote log, one CSV line per action or note. `side` is what our order buys: "no" for a resting YES ask, "yes"
// for a resting YES bid; `size` is what was showing at the best price on the order's side.
extern const char* const kQuoteLogHeader;
// An action's line comes in two parts, since its outcome is known only once the request is answered: the fields up to
// `tau`, taken from the snapshot it was decided on, then the detail (its reason and the outcome) with the line's end.
std::string quote_log_head(int64_t ms, const Snapshot& s, const QuoteAction& a);
std::string quote_log_tail(const QuoteAction& a, const std::string& outcome);
std::string quote_log_line(const QuoteNote& n);
