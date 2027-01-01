#include "orders.hpp"
#include "money.hpp"
#include <algorithm>

const char* state_name(State s) {
    switch (s) {
        case State::Intent: return "intent";
        case State::Sent: return "sent";
        case State::Resting: return "resting";
        case State::Partial: return "partial";
        case State::Filled: return "filled";
        case State::CancelPending: return "cancel_pending";
        case State::Canceled: return "canceled";
        case State::Rejected: return "rejected";
        case State::Unknown: return "unknown";
    }
    return "?";
}
bool terminal(State s) { return s == State::Filled || s == State::Canceled || s == State::Rejected; }

int64_t at_risk_cents(const Order& o) {
    int64_t open = 0;
    switch (o.state) {
        case State::Intent: case State::Sent: case State::Unknown: open = o.intent.count_e2 - o.filled_e2; break;
        case State::Resting: case State::Partial: case State::CancelPending: open = o.remaining_e2; break;
        default: break;
    }
    int64_t n = std::max<int64_t>(0, o.filled_e2 + open);
    if (!n) return 0;
    return (n * o.intent.price_e4 + 9999) / 10000 + money::taker_fee_cents(o.intent.price_e4, n);
}

Order* Orders::get(const std::string& cid) {
    auto it = orders_.find(cid);
    return it == orders_.end() ? nullptr : &it->second;
}
Order* Orders::get_by_order_id(const std::string& order_id) {
    auto it = by_order_id_.find(order_id);
    return it == by_order_id_.end() ? nullptr : get(it->second);
}
const Order* Orders::find(const std::string& cid) const {
    auto it = orders_.find(cid);
    return it == orders_.end() ? nullptr : &it->second;
}
const Order* Orders::by_order_id(const std::string& order_id) const {
    auto it = by_order_id_.find(order_id);
    return it == by_order_id_.end() ? nullptr : find(it->second);
}

bool Orders::add(const Intent& i, int64_t ns) {
    if (i.client_id.empty() || orders_.count(i.client_id) || i.count_e2 <= 0 || i.price_e4 <= 0 || i.price_e4 >= 10000) return false;
    Order o;
    o.intent = i;
    o.remaining_e2 = i.count_e2;
    o.updated_ns = ns;
    orders_.emplace(i.client_id, std::move(o));
    return true;
}

bool Orders::sent(const std::string& cid, int64_t ns) {
    Order* o = get(cid);
    if (!o || o->state != State::Intent) return false;
    o->state = State::Sent;
    o->updated_ns = ns;
    return true;
}

bool Orders::unknown(const std::string& cid, int64_t ns) {
    Order* o = get(cid);
    if (!o || (o->state != State::Sent && o->state != State::Unknown)) return false;
    o->state = State::Unknown;
    o->updated_ns = ns;
    return true;
}

// After the counts change: filled everything, partly filled, or nothing yet.
void Orders::settle_state(Order& o) {
    o.remaining_e2 = std::clamp<int64_t>(o.remaining_e2, 0, o.intent.count_e2 - o.filled_e2);
    if (o.state == State::CancelPending || o.state == State::Canceled) {
        if (o.remaining_e2 == 0 && o.filled_e2 == o.intent.count_e2) o.state = State::Filled;
        return;
    }
    if (o.remaining_e2 == 0) o.state = o.filled_e2 > 0 ? State::Filled : State::Canceled;
    else o.state = o.filled_e2 > 0 ? State::Partial : State::Resting;
}

bool Orders::created(const std::string& cid, const std::string& order_id, int64_t fill_e2, int64_t remaining_e2, int64_t ns) {
    Order* o = get(cid);
    if (!o) return false;
    bool fits = o->state == State::Sent || o->state == State::Unknown ||
                ((o->state == State::Partial || o->state == State::Filled) && (o->order_id.empty() || o->order_id == order_id));
    if (!o->order_id.empty() && o->order_id != order_id) return false;
    o->order_id = order_id;
    by_order_id_[order_id] = cid;
    o->filled_e2 = std::max(o->filled_e2, fill_e2);
    // An immediate-or-cancel order is finished once acknowledged: what didn't fill was canceled.
    o->remaining_e2 = o->intent.rest ? remaining_e2 : 0;
    if (o->state == State::Unknown || o->state == State::Sent) o->state = State::Resting;
    settle_state(*o);
    o->updated_ns = ns;
    return fits;
}

bool Orders::rejected(const std::string& cid, const std::string& code, int64_t ns) {
    Order* o = get(cid);
    if (!o || o->filled_e2 > 0) return false;
    // Kalshi's WebSocket can report a refused order canceled a few milliseconds before the refusal arrives (seen on
    // demo with a post-only order that would cross): the same outcome, as nothing rested or filled.
    if (o->state == State::Canceled) {
        o->note = code;
        o->updated_ns = ns;
        return true;
    }
    if (o->state != State::Sent && o->state != State::Unknown) return false;
    o->state = State::Rejected;
    o->remaining_e2 = 0;
    o->note = code;
    o->updated_ns = ns;
    return true;
}

bool Orders::missing(const std::string& cid, int64_t ns) {
    Order* o = get(cid);
    if (!o || o->state != State::Unknown || o->filled_e2 > 0) return false;
    return rejected(cid, "not on Kalshi", ns);
}

bool Orders::cancel_sent(const std::string& cid, int64_t ns) {
    Order* o = get(cid);
    if (!o || (o->state != State::Resting && o->state != State::Partial)) return false;
    o->state = State::CancelPending;
    o->updated_ns = ns;
    return true;
}

bool Orders::status(const std::string& order_id, const std::string& cid, const std::string& st, int64_t fill_e2, int64_t remaining_e2,
                    int64_t kalshi_ms, int64_t ns) {
    Order* o = order_id.empty() ? nullptr : get_by_order_id(order_id);
    if (!o && !cid.empty()) o = get(cid);
    if (!o) return false;   // not ours, or placed by hand
    bool fits = true;
    if (!o->order_id.empty() && !order_id.empty() && o->order_id != order_id) return false;
    if (o->order_id.empty() && !order_id.empty()) { o->order_id = order_id; by_order_id_[order_id] = o->intent.client_id; }
    if (st != "canceled" && st != "executed" && st != "resting") return false;
    if (kalshi_ms && kalshi_ms < o->kalshi_ms) return true;   // stale: a newer update was applied already
    if (kalshi_ms) o->kalshi_ms = kalshi_ms;
    if (o->state == State::Rejected) fits = false;   // we thought Kalshi never had it
    o->filled_e2 = std::min(o->intent.count_e2, std::max(o->filled_e2, fill_e2));
    if (st == "canceled") {
        o->state = State::Canceled;
        o->remaining_e2 = 0;
        if (o->filled_e2 == o->intent.count_e2) o->state = State::Filled;
    } else if (st == "executed") {
        o->state = State::Filled;
        o->remaining_e2 = 0;
    } else {   // resting
        if (terminal(o->state) && o->state != State::Rejected) fits = false;
        if (o->state != State::CancelPending) o->state = State::Resting;
        o->remaining_e2 = remaining_e2;
        settle_state(*o);
    }
    o->updated_ns = ns;
    return fits;
}

bool Orders::fill(const std::string& trade_id, const std::string& order_id, const std::string& cid, int64_t count_e2, int64_t fee_e4, int64_t ns) {
    Order* o = order_id.empty() ? nullptr : get_by_order_id(order_id);
    if (!o && !cid.empty()) o = get(cid);
    if (!o || count_e2 <= 0) return false;
    if (o->trade_ids.count(trade_id)) return true;   // seen already
    if (o->order_id.empty() && !order_id.empty()) { o->order_id = order_id; by_order_id_[order_id] = o->intent.client_id; }
    o->trade_ids.insert(trade_id);
    o->fill_sum_e2 += count_e2;
    o->fees_e4 += fee_e4;
    bool fits = o->fill_sum_e2 <= o->intent.count_e2 && o->state != State::Rejected && o->state != State::Intent;
    int64_t before = o->filled_e2;
    o->filled_e2 = std::min(o->intent.count_e2, std::max(o->filled_e2, o->fill_sum_e2));
    o->remaining_e2 = std::max<int64_t>(0, o->remaining_e2 - (o->filled_e2 - before));
    if (o->state == State::Sent || o->state == State::Unknown || o->state == State::Rejected) o->state = State::Resting;
    if (o->state != State::Canceled || o->filled_e2 == o->intent.count_e2) settle_state(*o);
    o->updated_ns = ns;
    return fits;
}

void Orders::settled(const std::string& event) {
    for (auto it = orders_.begin(); it != orders_.end();) {
        if (it->second.intent.event == event && terminal(it->second.state)) {
            by_order_id_.erase(it->second.order_id);
            it = orders_.erase(it);
        } else {
            ++it;
        }
    }
}

int64_t Orders::event_risk_cents(const std::string& event, const std::string& strategy) const {
    int64_t sum = 0;
    for (auto& [cid, o] : orders_)
        if (o.intent.event == event && (strategy.empty() || strategy_of(cid) == strategy)) sum += at_risk_cents(o);
    return sum;
}
int64_t Orders::total_risk_cents() const {
    int64_t sum = 0;
    for (auto& [_, o] : orders_) sum += at_risk_cents(o);
    return sum;
}
std::vector<std::string> Orders::in_state(State s) const {
    std::vector<std::string> out;
    for (auto& [cid, o] : orders_) if (o.state == s) out.push_back(cid);
    return out;
}
