#pragma once
// The life of each of our orders (Trading Mechanism Section 6):
//   INTENT -> SENT -> RESTING -> PARTIAL -> FILLED;  RESTING/PARTIAL -> CANCEL_PENDING -> CANCELED;
//   SENT -> REJECTED;  SENT -> UNKNOWN -> (whatever Kalshi says, or REJECTED if Kalshi never had it)
// A timeout is not a rejection, a cancel is not done until Kalshi confirms it, and a fill can arrive at any time,
// even before the order is acknowledged or after a cancel was sent.
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

enum class State { Intent, Sent, Resting, Partial, Filled, CancelPending, Canceled, Rejected, Unknown };
const char* state_name(State s);
bool terminal(State s);

enum class Buy { Yes, No };

struct Intent {
    std::string client_id, ticker, event;
    Buy side = Buy::Yes;
    int64_t price_e4 = 0;   // limit price of the side bought: the NO price when buying NO
    int64_t count_e2 = 0;
    bool rest = false;      // a resting post-only order (maker) instead of immediate-or-cancel (taker)
    int64_t expire_s = 0;   // expiry of a resting order, UTC seconds
    std::string reason;     // why the model wanted it
};
// Kalshi has one YES book: buying YES is a bid at p, buying NO at q is an ask (selling YES) at 1 - q.
inline const char* api_side(Buy b) { return b == Buy::Yes ? "bid" : "ask"; }
inline int64_t yes_price_e4(const Intent& i) { return i.side == Buy::Yes ? i.price_e4 : 10000 - i.price_e4; }
// The strategy an order belongs to: its client ID up to the first "-" ("e9m", "e10m").
inline std::string strategy_of(const std::string& client_id) { return client_id.substr(0, client_id.find('-')); }

struct Order {
    Intent intent;
    State state = State::Intent;
    std::string order_id, note;
    int64_t filled_e2 = 0;      // the larger of what fills added up to and what Kalshi reported
    int64_t remaining_e2 = 0;   // still on the book (resting states) or possibly on it (sent, unknown)
    int64_t fill_sum_e2 = 0;    // from individual fills, without duplicates
    int64_t fees_e4 = 0;        // fees on those fills, dollars x 10,000
    int64_t updated_ns = 0;
    int64_t kalshi_ms = 0;      // Kalshi's time of the last status applied; older updates are ignored (they arrive unordered)
    std::set<std::string> trade_ids;
};

// Worst-case loss if every contract that is filled, or could still fill, settles against us:
// the limit price plus the taker fee per order, in cents, rounded up.
int64_t at_risk_cents(const Order& o);

class Orders {
public:
    // Each returns false when the event does not fit the order's state: an anomaly to log and pause on.
    // Where Kalshi's word conflicts with ours, Kalshi's is kept, since knowing an order exists is the safe side.
    bool add(const Intent& i, int64_t ns);
    bool sent(const std::string& cid, int64_t ns);
    bool unknown(const std::string& cid, int64_t ns);                     // timeout, 408, 5xx, order_in_progress
    bool created(const std::string& cid, const std::string& order_id, int64_t fill_e2, int64_t remaining_e2, int64_t ns);
    bool rejected(const std::string& cid, const std::string& code, int64_t ns);
    bool missing(const std::string& cid, int64_t ns);                     // unknown, and Kalshi doesn't have it
    bool cancel_sent(const std::string& cid, int64_t ns);
    // An order update from Kalshi (user_orders channel or REST): status is resting, canceled, or executed.
    // kalshi_ms is Kalshi's last-update time; an update older than one already applied is ignored.
    bool status(const std::string& order_id, const std::string& cid, const std::string& st, int64_t fill_e2, int64_t remaining_e2,
                int64_t kalshi_ms, int64_t ns);
    // A fill. price_e4 is the price of the side we bought; duplicates (same trade_id) are ignored.
    bool fill(const std::string& trade_id, const std::string& order_id, const std::string& cid, int64_t count_e2, int64_t fee_e4, int64_t ns);
    void settled(const std::string& event);

    const Order* find(const std::string& cid) const;
    const Order* by_order_id(const std::string& order_id) const;
    // At risk on one event: every order's, or only one strategy's.
    int64_t event_risk_cents(const std::string& event, const std::string& strategy = "") const;
    int64_t total_risk_cents() const;
    std::vector<std::string> in_state(State s) const;
    const std::map<std::string, Order>& all() const { return orders_; }

private:
    Order* get(const std::string& cid);
    Order* get_by_order_id(const std::string& order_id);
    void settle_state(Order& o);
    std::map<std::string, Order> orders_;           // by client_order_id
    std::map<std::string, std::string> by_order_id_;
};
