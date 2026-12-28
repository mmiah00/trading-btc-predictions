#pragma once
// The last check before any order (plan Section 12; Decisions 69 and 73). It can only say no.
#include "orders.hpp"
#include <cstdint>
#include <string>

struct Limits {
    int64_t event_loss_cents = 100;     // most that can be lost on one event: 4% of $25
    int64_t open_risk_cents = 200;      // most at risk at once, across events: 8%
    int64_t daily_stop_cents = 2500;    // losses in one New York day that stop trading until a person restarts it
    int64_t max_order_e2 = 100;         // one contract per order at $25 (Decision 73)
    int depth_share_pct = 25;           // a taking order may use at most this share of the displayed size
    int64_t min_price_e4 = 100, max_price_e4 = 9900;
    int64_t tick_e4 = 100;              // KXBTCD trades in whole cents
};

struct Verdict {
    bool ok = false;
    std::string why;
};

class RiskGate {
public:
    explicit RiskGate(Limits l = {}) : lim_(l) {}
    // displayed_e2: size shown at the price being taken (ignored for resting orders). cash_cents: available balance.
    Verdict check(const Intent& i, const Orders& orders, int64_t displayed_e2, int64_t cash_cents) const;

    // Profit or loss in cents once an event settles (fees included), dated in New York time.
    void realized(int64_t cents, int64_t now_s);
    int64_t today_cents(int64_t now_s) const;
    // A serious halt stays until a person clears it (plan Section 12, Unattended trading).
    void halt(const std::string& why) { halted_ = why; }
    void clear_halt() { halted_.clear(); }
    const std::string& halted() const { return halted_; }
    const Limits& limits() const { return lim_; }

private:
    Limits lim_;
    std::string halted_;
    int64_t day_key_ = 0, day_cents_ = 0;
};
