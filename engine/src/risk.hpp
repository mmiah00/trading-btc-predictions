#pragma once
// The last check before any order (plan Section 12; Decisions 69, 73, 94 and 95). It can only say no. Its limits are
// shares of the basis, the account's balance the test's sizing is taken from (Decision 95); until the basis is set, it
// refuses every order. One gate serves every strategy: the limit on one event holds for each strategy (its orders are
// those whose client IDs begin with its prefix, strategy_of) and for the account, which is 8% while E9-M and E10-M both
// run (Decision 94).
#include "orders.hpp"
#include <cstdint>
#include <string>

struct Limits {
    double event_pct = 4;               // most one strategy can lose on one event ($1 at $25)
    double account_event_pct = 4;       // most the account can lose on one event: 8 while E9-M and E10-M both run
    double open_pct = 8;                // most at risk at once, across events ($2 at $25)
    double daily_stop_pct = 100;        // losses in one New York day that stop trading until a person restarts it: the
                                        // owner's bad-day limit ($25 at $25)
    int64_t max_order_e2 = 10'000;      // a guard against a wrong balance reading: never more than 100 contracts in one order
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
    // The balance the limits are shares of, in cents. Today's losses recorded before it was set are checked then.
    void set_basis(int64_t cents);
    int64_t basis_cents() const { return basis_; }
    // A share of the basis in cents, rounded down (0 until the basis is set).
    int64_t share_cents(double pct) const;
    int64_t event_loss_cents() const { return share_cents(lim_.event_pct); }
    int64_t account_event_loss_cents() const { return share_cents(lim_.account_event_pct); }
    int64_t open_risk_cents() const { return share_cents(lim_.open_pct); }
    int64_t daily_stop_cents() const { return share_cents(lim_.daily_stop_pct); }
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
    int64_t day_key_ = 0, day_cents_ = 0, basis_ = 0;
};
