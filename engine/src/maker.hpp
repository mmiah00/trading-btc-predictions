#pragma once
// E9-M's quoting rule (plan Section 13, "E9-M"; Decisions 78-83): which strike to rest one YES ask on, when that
// order must be canceled, and the margin it must clear. It only decides, from a pricing Snapshot; it places nothing.
// The shadow quoter (shadow.hpp) runs it without orders, and the live engine will run the same code.
//
// Not applied yet: E1's index-move threshold and maximum quote age (Decision 82). Until E1 gives them, the p1 rule
// and the 60-second expiry stand alone; the shadow log keeps the index at each step so they can be judged later.
#include "pricer.hpp"
#include <optional>
#include <string>

struct MakerSettings {
    int64_t m0_e4 = 100;            // m0: the smallest margin, 1 cent
    double k = 2;                   // the margin's multiple of the BTC move expected while an order can't be pulled
    double latency_s = 1.0;         // L: the 95th percentile of cancel latency. A placeholder until Decision 85's
                                    // measurement from the server
    int64_t min_ask_e4 = 300;       // YES asks of 3 cents...
    int64_t max_ask_e4 = 2000;      // ...to 20 cents
    int64_t window_ms = 3'600'000;  // quote from 60 minutes before settlement...
    int64_t cutoff_ms = 600'000;    // ...until 10 minutes before (the first run's cutoff, Decision 83)
};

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

// Why nothing may be quoted now, or "" when quoting is allowed: no event, outside the window, past the cutoff, or the
// forecast not ok (no index, a stale forecast, a release hour; the Snapshot's own reason).
std::string quote_blocked(const Snapshot& s, const MakerSettings& ms);

struct Candidate {
    size_t strike = 0;  // index into Snapshot::strikes
    int64_t ask_e4 = 0, ask_size_e2 = 0;
    double p1 = 0;
    Margin margin;
};
// The strike to join now, if any: among strikes above the expected settlement whose best YES ask is 3 to 20 cents
// and at least p1 + m, the one with the largest ask - p1; ties go to the lower strike. Join only: the order would rest
// at that best ask, never better. Call it only when quote_blocked is "".
std::optional<Candidate> choose(const Snapshot& s, double delay_s, const MakerSettings& ms);

// Why a resting YES ask must be canceled now, or "" to keep it:
//   data     the forecast isn't ok, or the strike's book is untrusted or gone
//   cutoff   10 minutes to settlement
//   margin   p1 rose so that the ask is below p1 + m/2 (a new order needs the full m again)
//   outbid   a lower YES ask is showing, so ours is no longer the best; re-join there if it still qualifies
// An ask level that empties leaves ours alone at the front, which is still the best, so that is no reason.
std::string cancel_reason(const Snapshot& s, const std::string& ticker, int64_t price_e4, double delay_s,
                          const MakerSettings& ms);
