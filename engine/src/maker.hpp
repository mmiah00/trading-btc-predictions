#pragma once
// The maker rules (plan Section 13): which strike to rest one order on, when that order must be canceled, and the
// margin it must clear. It only decides, from a pricing Snapshot; it places nothing. The shadow quoter (shadow.hpp)
// runs it without orders, and the live engine (quoter.hpp) runs the same code.
//
//   E9-M   (b_longshot_maker; Decisions 78-83) YES asks of 3 to 20 cents on strikes above the expected settlement,
//          from 60 to 10 minutes before settlement
//   E10-M  (b_favorite_maker; Decision 94) the favorite at 65 to 90 cents from either side of the book: a YES bid of
//          66 to 90 cents or a YES ask (a NO bid) of 10 to 34 cents, from 60 to 30 minutes before settlement, never
//          for events settling 8 a.m. to noon New York time, and never on a strike E9-M holds
// Both join only (the order rests at the best price on its side, never better) and need the same margin over p1.
//
// Not applied yet: E1's index-move threshold and maximum quote age (Decision 82). Until E1 gives them, the p1 rule
// and the 60-second expiry stand alone; the shadow log keeps the index at each step so they can be judged later.
#include "orders.hpp"
#include "pricer.hpp"
#include <optional>
#include <set>
#include <string>
#include <vector>

struct MakerSettings {
    int64_t m0_e4 = 100;            // m0: the smallest margin, 1 cent
    double k = 2;                   // the margin's multiple of the BTC move expected while an order can't be pulled
    double latency_s = 1.0;         // L: the 95th percentile of cancel latency. A placeholder until Decision 85's
                                    // measurement from the server
    // Resting YES asks (NO bids) at the best ask, from min_ask to max_ask, both included (whole cents).
    bool asks = true;
    int64_t min_ask_e4 = 300;       // YES asks of 3 cents...
    int64_t max_ask_e4 = 2000;      // ...to 20 cents
    bool above_mean = true;         // asks only on strikes above the expected settlement
    // Resting YES bids at the best bid, from min_bid to max_bid, both included. E9-M quotes none.
    bool bids = false;
    int64_t min_bid_e4 = 6600;
    int64_t max_bid_e4 = 9000;
    int64_t window_ms = 3'600'000;  // quote from 60 minutes before settlement...
    int64_t cutoff_ms = 600'000;    // ...until 10 minutes before (the first run's cutoff, Decision 83)
    std::vector<int> skip_hours;    // New York hours of settlement (0-23) whose events are never quoted
};

// E9-M's rule, as registered (b_longshot_maker): the defaults above.
MakerSettings e9m_rule();
// E10-M's rule, as registered (b_favorite_maker): YES bids above 65 and at most 90 cents, YES asks from 10 and under 35
// cents, at any strike; from 60 to 30 minutes before settlement; not for the 8:00 to 11:00 settlements in New York.
MakerSettings e10m_rule();
// The lowest price the rule ever pays for the side it buys, which is where the fewest contracts fit in a budget: 100
// minus the highest YES ask, or the lowest YES bid.
int64_t lowest_pay_e4(const MakerSettings& ms);

// m = max(m0, k * delta * dollar_vol * sqrt(L + D)) for one strike.
struct Margin {
    double delta = 0;       // the change in p1 per dollar of BTC: the shape's density at the strike over the width
    double dollar_vol = 0;  // the forecast's BTC volatility, in dollars per square-root second
    double m = 0;           // the required margin as a probability (0.01 is 1 cent)
};
// Before the settlement window starts, the expected settlement moves dollar for dollar with the index, which is why
// delta needs no other factor; quoting stops 10 minutes before the window.
Margin margin(const Distribution& d, double center, double strike, double delay_s, const MakerSettings& ms);

// D, how old the data behind a decision is: the index's age plus the time between decisions.
double data_delay_s(const Snapshot& s, double tick_s);

// Why nothing may be quoted now, or "" when quoting is allowed: no event, outside the window, past the cutoff, an
// hour of settlement the rule skips, or the forecast not ok (no index, a stale forecast, a release hour; the
// Snapshot's own reason).
std::string quote_blocked(const Snapshot& s, const MakerSettings& ms);

struct Candidate {
    size_t strike = 0;      // index into Snapshot::strikes
    Buy side = Buy::No;     // No: a resting YES ask (a NO bid at 100 minus it); Yes: a resting YES bid
    int64_t yes_e4 = 0;     // the YES price it would rest at: the best ask, or the best bid
    int64_t size_e2 = 0;    // what was showing at that price
    double p1 = 0;
    Margin margin;
    double edge() const { return side == Buy::No ? double(yes_e4) / 10000 - p1 : p1 - double(yes_e4) / 10000; }
    int64_t pay_e4() const { return side == Buy::No ? 10000 - yes_e4 : yes_e4; }   // the price of the side bought
};
// The strike and side to join now, if any: among the best YES asks in the rule's range that are at least p1 + m (on
// strikes above the expected settlement, if the rule says so) and the best YES bids in its range that are at most
// p1 - m, the one with the largest margin over p1 (ask - p1, or p1 - bid); ties go to the lower strike. Strikes in
// `taken` (markets another rule holds) are skipped. Join only: the order would rest at that best price, never better.
// Call it only when quote_blocked is "".
std::optional<Candidate> choose(const Snapshot& s, double delay_s, const MakerSettings& ms,
                                const std::set<std::string>* taken = nullptr);
// Whether some strike's best price is one choose() would consider, the margin aside. When quoting is allowed, this is
// true and choose() finds nothing, the p1 margin is what stops a quote.
bool any_in_range(const Snapshot& s, const MakerSettings& ms, const std::set<std::string>* taken = nullptr);

// Why a resting order must be canceled now, or "" to keep it. `side` is the side it buys (No for a YES ask) and
// yes_e4 its YES price.
//   data     the forecast isn't ok, or the strike's book is untrusted or gone
//   cutoff   the rule's cutoff before settlement (10 minutes for E9-M, 30 for E10-M)
//   margin   p1 moved so that an ask is below p1 + m/2, or a bid above p1 - m/2 (a new order needs the full m again)
//   outbid   a better price is showing on our side (a lower YES ask, a higher YES bid), so ours is no longer the
//            best; re-join there if it still qualifies
// A level that empties leaves ours alone at the front, which is still the best, so that is no reason.
std::string cancel_reason(const Snapshot& s, const std::string& ticker, Buy side, int64_t yes_e4, double delay_s,
                          const MakerSettings& ms);
