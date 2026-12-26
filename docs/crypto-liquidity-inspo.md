# BTC prediction market project: applications from FINM 35600

This combines the project ideas from Weeks 1–5 of the crypto liquidity course and the five interview guides, grouped by topic. It complements `kalshi_project_notes.md`, which covers the market microstructure course.

**How to read it**
- Tags show where an idea started: W3 is Week 3, IG4 is interview guide 4. Many applications to Kalshi go beyond the course.
- "Checked" facts came from web sources in December 2026. Confirm them before relying on them.
- Ideas are proposals until approved in the project's Decision Log. None has been tested on Kalshi data.
- Numerical examples use assumed inputs.

## 1. Check first

1. **Missing-data rule (W5).** Kalshi BTC and general crypto contract terms say strikes resolve No if data is unavailable at expiration, and the crypto terms also cover incomplete data. This is a one-sided risk for YES positions. Confirm which terms govern KXBTCD.
2. **Start recording (W2).** Capture Kalshi books and the depth of the BTC exchanges behind BRTI. Depth you miss is hard or impossible to rebuild.
3. **Settlement values (W2).** BRTI is now calculated every 200 milliseconds. Confirm which 60 seconds of values Kalshi averages.
4. **Liquidity rewards (W1, W4).** Kalshi's Liquidity Incentive Program is listed to end January 1, 2027, and no extension was found. Leave it out of your economics.

## 2. Reference price and data

- **Build the BRTI proxy from order books, not last trades (W2).** BRTI consolidates constituent books, excludes a venue whose mid is more than 5% from the median and leaves out books more than 10 seconds old. As of August 2026 the constituents were Bitstamp, Bullish, Coinbase, Crypto.com, Gemini, Kraken and LMAX Digital. Check access and data terms.
- **Widen the buffer when venues disagree (W2).**
- **Never fall back silently (W5).** If the proxy loses sources, flag a degraded mode and stop opening positions.
- **Distinguish no depth from unseen depth (W5).** Record each level as observed, observed empty or unobserved.
- **Signals to test (W2).**
  - Use the raw perp premium rather than the funding rate, which a clamp often holds flat.
  - Estimate spot as perp mid ÷ (1 + smoothed basis), and see whether it leads your proxy.
- **Outside price checks (W1, W5).**
  - Option call spreads give strike probabilities that include volatility skew. They are risk-neutral and expiry times differ.
  - Hyperliquid's daily BTC binary settles at 06:00 UTC (1 a.m. ET in winter) on its own mark price. Compare it with a matching Kalshi event if one is listed.

## 3. Probability model and strike selection

- **Price the settlement value (W3, W5).** The probability is N(d₂), adjusted for the 60-second average. A call's delta, N(d₁), is not that probability.
- **A move in the final seconds counts only partly (W2).** One lasting the last 10 seconds gets one-sixth of the weight.
- **Volatility edge is near zero at the money (W3).** If your volatility is 10% above the market's, in a simple normal model:

| Strike distance above spot | Market | Your value | Gap |
|---|---|---|---|
| 0 standard deviations | 50¢ | 50¢ | 0¢ |
| 0.25 | 40.1¢ | 41.0¢ | 0.9¢ |
| 1 | 15.9¢ | 18.2¢ | 2.3¢ |
| 2 | 2.3¢ | 3.5¢ | 1.2¢ |

- **Proposed change to Decision 4:** widen the starting strikes to about 1.5 standard deviations either side. Near the money, look for edge in reading the current price better or faster.
- **Require a robust edge (W3).** It should survive both a low and a high volatility estimate.
- **Handle data gaps (W5).** Skip returns that span a gap and warm the volatility average up again. State its half-life: a 30-minute time constant is about a 21-minute half-life.

## 4. Sizing, capital and capacity

- **Set a hurdle (W1).** Profit should beat your next-best use of the money plus running costs. With $10,000, a 10% hurdle and $50 monthly hosting, that is $1,600 a year, or 80,000 contracts at a 2¢ net edge.
- **Add a capacity gate (W5).** That example needs about 9 filled contracts every hour. At a 10% share of trading, about 90 must trade at your strikes each hour.
- **Don't assume fast recycling (W1).** Capital turns over only when another trade with edge and depth exists.
- **Size with Kelly, not return on capital (W1).** The Kelly fraction is (p − cost) / (1 − cost), before your fractional multiplier and caps.
- **Keep a full capital ledger (W4).** Include cash locked by resting orders, worst-case fills across strikes and running costs. Whether KXBTCD qualifies for collateral return is unconfirmed.
- **Track net exposure per event (W3).** Add up spot and volatility sensitivity across strikes.

## 5. Execution and quoting

- **Resting is not automatically safe (W4).** One study of Kalshi contracts found takers lost almost 32% on average and makers about 10%. These are averages across markets, not your expected result.
- **Write a self-imposed service standard (W4).** Define quote width, size and eligible time, with a clear denominator for coverage. Don't set targets for fill count or profit.
- **Use session settings (W4, W5).** Separate US weekday hours, weeknights, and weekends and holidays. Keep them only if recorded results differ.
- **Cap size by thin-book depth (W4, W5).** Use a fraction of 10th-percentile depth, never exceeding your own cap.
- **Reprice on a timer (W3).** With spot unchanged, an out-of-the-money value of 16¢ at 60 minutes can fall to 8¢ at 30.
- **Block self-trading (W1).**
- **Simulate real order behavior (IG4).** A touched price isn't a fill, and a cancel request isn't a cancellation until acknowledged.

## 6. Risk controls and contingencies

Kalshi features found in December 2026, to verify and test:
- Order groups cancel resting orders once fills exceed a limit within 15 seconds.
- Orders can be post-only, expire, or cancel on an exchange pause.
- There is a self-trade prevention setting and a Cancel All action.
- Cancel-on-disconnect was reported for the FIX interface only, by a secondary source.
- There is a scheduled Thursday maintenance pause, 03:00–05:00 ET.

Proposed controls:
- Put each event's quotes in an order group.
- Write a trigger, reduced mode and recovery condition for stale data, volatility spikes, exchange pauses and expiry days (W4).
- **Price each halt rule (IG4).** Halt when the probability of bad conditions exceeds G / (G + L): G is profit lost by halting unnecessarily, L is loss avoided. With a 5% base rate, 80% detection and 10% false alarms, only about 30% of warnings are real.
- **Reconcile daily (IG4).** Purchases, sales, settlements, fees, deposits and withdrawals should explain the whole balance change. Halt on unexplained differences.
- Measure actual cancel latency before relying on it (W4).
- Watch venue risk, including state legal actions against Kalshi. A New York injunction hearing was tentatively set for January 7–8, 2027.

## 7. Testing and evaluation

- **Score fixed buckets (IG3).** Group by strike distance, time to settlement and session, with fixed weights. A calibrated forecast has expected log loss of 0.69 at 50¢ and 0.33 at 10¢, so changing the mix changes the average.
- **Track markouts (W4).** Report them by the same buckets and at several horizons. Set a stop rule for persistently negative ones.
- **Test changes by hourly event (IG3).** Randomly assign quote width or timer within a session block, and analyze by event.
- **Stress the edge (W1).** Try half the edge and half the fills.
- **Report break-even points (IG5).** Find the extra cost, volatility error or delay that removes the edge, and report stress loss separately.
- **Check concentration (W3).** Remove the best 5% of events and see what remains.
- **Compare claimed with realized edge (W1).**
- **Expect losing months (W1).** With a real 2¢ edge, 50¢ noise and 720 equal, independent trades, about 14% of months still lose.
- **Retest published biases (W2).** Test the upside-strike bias only on data after its December 2, 2026 publication.

## 8. Process

- **Write a one-page go/no-go memo at each phase gate (W1).** State the recommendation, economics, three risks and what would change your mind.
- **Control changes (W2).** Version the proxy and model, and don't alter them midway through an evaluation.
- **Use it as a portfolio piece (IG4).** Review data and timing, accounting, research design, communication and reproducibility. Report negative results honestly.

## Suggested order

1. Check the four items in Section 1.
2. Recorder and BRTI proxy.
3. Baseline model, fixed-bucket scoring and the hurdle and capacity gates.
4. Paper trading with taker orders, daily reconciliation and halt rules.
5. Resting orders with order groups, markouts and size caps.
6. Session settings and event-level experiments, once there is enough data.
