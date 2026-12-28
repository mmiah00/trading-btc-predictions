#include "risk.hpp"
#include "money.hpp"
#include "schedule.hpp"

static int64_t ny_day_key(int64_t now_s) {
    NyTime t = ny_time(now_s);
    return int64_t(t.year) * 10000 + t.month * 100 + t.day;
}

void RiskGate::realized(int64_t cents, int64_t now_s) {
    int64_t k = ny_day_key(now_s);
    if (k != day_key_) { day_key_ = k; day_cents_ = 0; }
    day_cents_ += cents;
    if (day_cents_ <= -lim_.daily_stop_cents) halt("daily loss stop reached");
}

int64_t RiskGate::today_cents(int64_t now_s) const { return ny_day_key(now_s) == day_key_ ? day_cents_ : 0; }

Verdict RiskGate::check(const Intent& i, const Orders& orders, int64_t displayed_e2, int64_t cash_cents) const {
    if (!halted_.empty()) return {false, "halted: " + halted_};
    if (i.count_e2 <= 0 || i.count_e2 % 100) return {false, "count must be whole contracts"};
    if (i.count_e2 > lim_.max_order_e2) return {false, "more contracts than one order may have"};
    if (i.price_e4 < lim_.min_price_e4 || i.price_e4 > lim_.max_price_e4 || i.price_e4 % lim_.tick_e4) return {false, "price off the grid or out of range"};
    if (!i.rest && displayed_e2 * lim_.depth_share_pct < i.count_e2 * 100) return {false, "order is too large a share of the displayed size"};
    Order o;
    o.intent = i;
    o.remaining_e2 = i.count_e2;
    int64_t cost = at_risk_cents(o);
    if (orders.event_risk_cents(i.event) + cost > lim_.event_loss_cents) return {false, "event loss limit"};
    if (orders.total_risk_cents() + cost > lim_.open_risk_cents) return {false, "limit on money at risk"};
    if (cost > cash_cents) return {false, "not enough cash"};
    return {true, ""};
}
