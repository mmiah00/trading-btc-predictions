# Kalshi BTC Trading Bot — Project Plan

**Last updated:** December 25, 2026 · **Owner chat:** Brainstorming

This is the shared reference for every chat in this project. When a chat makes a decision that changes something here, record it in the Decision Log (Section 4) and update the relevant section. Nothing in this document is financial advice.

---

## 1. Goal

Build an automated system that trades Kalshi's KXBTCD ("Bitcoin price above/below") contracts. For every strike in an event, the system estimates the probability that BTC settles above that strike, compares it with the market's prices, and trades only where the difference exceeds fees, spread, and a safety buffer.

## 2. Core framing

The model does not predict BTC's price. It produces a **probability distribution for the settlement value** at a given time, and from that, P(settlement > K) for every strike K. Each contract is effectively a cash-or-nothing binary option, and the project borrows its thinking from options pricing.

This has three consequences that apply to every workstream. First, models are scored with probabilistic metrics (log loss, Brier score, calibration), never with "accuracy." Second, the benchmark is the market's own implied probability, not a coin flip; published evidence (Section 3.5) shows the market is a strong forecaster, so beating it is the bar. Third, the market's strike ladder is also an input: it reveals the market's own distribution (its center and width), and most trades come from disagreeing with one of those two things — for example, believing the true spread of outcomes is wider than the market prices, or seeing spot move before the book catches up.

The trade condition, for buying YES at ask price `a`: `edge = p_model − a − fee(a)`, and trade only if `edge > buffer`. For NO, compare `1 − p_model` against the NO ask the same way. Resting (maker) orders pay no fee on KXBTCD but must be discounted for the chance of not filling and for being filled mostly when the price is moving against you; the exact take-versus-rest rule is in Section 6, Layer 3.

### Edge map: where each kind of edge would come from

A binary contract's sensitivity to volatility depends on how far the strike is from the current price. Right at the money, the contract is worth about 50¢ whether volatility is high or low, so a better volatility forecast adds almost nothing there. Measuring distance in standard deviations, `z = ln(S/K) / (σ·√τ_eff)`, gives a map of where to look for edge (bucket boundaries are rough and will be set from data):

| Strike position | What moves the price | Plausible edge | Experiments |
|---|---|---|---|
| Near the money (\|z\| below ~0.5) | Spot moves; nearly insensitive to volatility | Speed: reacting before the order book updates | E1, E2 |
| Middle (\|z\| ~0.5 to 1.5) | Volatility | Better volatility forecasting and timing | E5, E6 |
| Far (\|z\| above ~1.5) | Tail shape and pricing biases | Structural biases (Section 3.5) and ladder shape | E4 |
| Any strike, final 60 seconds | The partly locked-in settlement average | Pricing the locked-in portion correctly | E3 |

Because near-the-money edge can only come from speed, the starting slice (Decision 4) depends on Experiment E1 (Section 9).

## 3. Market facts (verified December 2026 — re-check before relying on them)

### 3.1 Structure

Kalshi organizes contracts as **series → event → market**. The series is KXBTCD. An event is one settlement time (for example, `KXBTCD-26DEC2515` for December 25, 2026 at 3pm ET). A market is one strike within that event ("$49,400 or above"). KXBTCD markets use `strike_type: "greater"` with a `floor_strike` and no cap, so the ladder as a whole is a cumulative distribution. Kalshi runs hourly events as well as a daily 5pm ET ladder. A parallel series, KXBTC, lists "between $X and $Y" buckets, but it trades far less volume; we use KXBTCD and build buckets synthetically if needed.

Implementation rules: never parse strikes out of ticker strings (read `floor_strike` and `strike_type`); subscribe to the `market_lifecycle_v2` channel because strikes can change after listing; always paginate `/markets` (default page 100, max 1,000) so long ladders aren't silently truncated; and respect each market's `open_time`, since an event can exist before its ladder is tradeable.

### 3.2 Settlement

A KXBTCD market resolves YES if the **simple average of the 60 one-second prints of CF Benchmarks' Bitcoin Real-Time Index (BRTI)** in the minute before the settlement time is above the strike (check `strike_type` for exact boundary handling). No single exchange's price matters. Live second-by-second BRTI is a licensed feed, so whether to license it or approximate it with constituent-exchange data is an open question (Section 12). Settled markets report the actual settlement average in `expiration_value`, which gives free ground truth for every past event and a way to measure how far any proxy drifts from the real index.

### 3.3 Fees

The taker fee is `round_up(0.07 × C × P × (1 − P))`, with P in dollars and C the number of contracts. It peaks at 1.75¢ per contract at a 50¢ price and is 0.63¢ per contract at 10¢ or 90¢. KXBTCD charges **no maker fee**: a resting order that fills pays nothing, and cancelling is free. There is no settlement fee. Scheduled fee changes are published at `GET /series/fee_changes`. Backtests must charge the fee that was in force on each simulated trade's date.

### 3.4 API

| Topic | Fact | Implication for us |
|---|---|---|
| REST access | Market data (markets, events, trades, candles, order books) is public; orders and portfolio need a signed API key (Ed25519 recommended, RSA-PSS supported). Signature covers timestamp + method + path, excluding the query string. | Kalshi has no official R SDK, but R research only needs public data, so plain REST calls (e.g., the httr2 package) with no key are enough. Signed requests are only needed by the C++ recorder and engine. |
| WebSocket | The handshake must be signed even for public channels. Useful channels: `orderbook_delta` (snapshot then deltas with sequence numbers), `ticker`, `trade`, `market_lifecycle_v2`, `fill`, `user_orders`, `market_positions`. | The recorder needs a key from day one; detect sequence gaps and resnapshot. |
| Number formats | Prices are fixed-point dollar strings (`*_dollars`), counts are `*_fp` strings. Integer-cent fields were removed in 2026. | Parse as decimals, never floats. Ignore tutorials older than 2026. |
| Order book | Bids only, for YES and NO. | Best YES ask = 1 − best NO bid. |
| Candles | 1-minute, 1-hour, and 1-day bars. | Months of lower-fidelity price history are available for backtests. |
| Historical tier | Older data moves to `/historical/*` endpoints after a moving cutoff (`GET /historical/cutoff`). Live endpoints silently omit archived markets. | Backfill scripts must query both tiers and merge by ticker. |
| Past order books | No endpoint returns historical depth. | Depth exists only if we record it. Start recording immediately. |
| Rate limits | Basic tier is roughly 20 reads and 10 writes per second; cancels are cheap; 429 responses carry no Retry-After. | Use WebSocket instead of polling; exponential backoff. |
| Demo environment | Separate servers and separate keys. | All execution code runs on demo before production. |

### 3.5 Evidence about where edge is (and isn't)

CF Benchmarks' December 2, 2026 report found that on settled daily KXBTCD contracts, the market's quotes had a better Brier score (0.0966) than lognormal models using either options-implied volatility (0.0979) or trailing realized volatility (0.0972). The same report found one persistent bias: upside strikes priced between 2¢ and 35¢ settled YES about 3 percentage points less often than priced since June 2026, so buying YES at the ask lost about 4.5¢ per contract after fees (statistically significant), while buying NO on those strikes earned about 1.4¢ (not significant).

An open-source project built for these markets (kalshibtc on GitHub) found its model beat plain volatility bands in walk-forward tests, but the Kalshi mid was the better forecaster over 31 days of real quotes. Exchange volume-flow features gave a small, measurable gain; 2–24 hour trend features did not help.

**Takeaway:** a model built only on past prices is unlikely to beat the market by itself. The most plausible sources of edge are better volatility forecasting, reacting to spot moves faster than the order book, structural biases like the one above, and execution (resting orders that pay no fee).

## 4. Decision log

| # | Decision | Rationale | Date |
|---|---|---|---|
| 1 | The model outputs a probability distribution, not a point forecast. | Contracts are binary options; every strike needs a probability. | Dec 25, 2026 |
| 2 | Statistical model first. ML only as a second layer that must beat the statistical baseline out of sample. No reinforcement learning for probabilities (possibly revisited later for execution only). | Low-noise, few-parameter models calibrate well with limited data; probability estimation is a supervised problem. | Dec 25, 2026 |
| 3 | The market's price is both the benchmark and a blend input. The blend weights may vary with a small set of inputs (time left, strike distance, disagreement between exchanges, one-sided order flow), tested in E6. | The market is a strong forecaster; blending also limits large bets when the model disagrees wildly. How much to trust the market plausibly changes with conditions, but a flexible blend overfits easily, so inputs stay few. Revised Dec 25, 2026. | Dec 25, 2026 |
| 4 | Starting slice: KXBTCD hourly events, last ~60 minutes before settlement, strikes with real liquidity. Near-the-money strikes are included only if E1 finds a tradable catch-up delay; otherwise the slice is middle and far strikes. | Roughly 24 settlements a day gives the fastest path to a trustworthy evaluation. Near the money, speed is the only plausible edge (Section 2 edge map). Revised Dec 25, 2026. | Dec 25, 2026 |
| 5 | Record every KXBTCD event and strike continuously from day one. | Kalshi provides no historical order books. | Dec 25, 2026 |
| 6 | Stack: C++ for the live engine and the recorder; R for all research (data analysis, volatility models, backtesting, ML); data stored as Parquet. No Python. | R has the strongest time-series and volatility tooling (rugarch, highfrequency) and connects cleanly to C++ through Rcpp. One research language avoids duplicate model implementations. Revised from Python on Dec 25, 2026. | Dec 25, 2026 |
| 7 | The pricing core is written once in C++ and called from R through Rcpp, packaged as an R package. | Backtest and live trading must run identical pricing code. | Dec 25, 2026 |
| 8 | Short model lookback, long backtest. | How much history the model reads is a separate question from how many events are needed to judge it. | Dec 25, 2026 |
| 9 | Dashboard is built last. | Not needed until the system trades. | Dec 25, 2026 |
| 10 | Experiment E1 runs in Phase 0, before any order logic is written. Its result decides whether near-the-money speed trading and low-latency infrastructure are pursued. | E1 needs only the recorder and timestamps, and a negative result removes a whole strategy and its infrastructure cost early. | Dec 25, 2026 |

## 5. System architecture

```
  Kalshi WebSocket/REST ─┐
                         ├──► Recorder ──► Parquet store ──► Research (R)
  BTC spot feed(s) ──────┘   (all events,   (partitioned     vol models, calibration,
  (BRTI or proxy)             all strikes)   by date)        backtester, ML layer
                                                                  │
                                                                  │ fitted parameters
                                                                  ▼
                                               Pricing core (shared C++ library)
                                                                  │
                                                                  ▼
                              Live engine (C++)
                              ├─ market state and local order books
                              ├─ pricing: P(settle > K) for every strike
                              ├─ strategy: edge vs. fees, sizing
                              ├─ risk checks, automatic halts, kill switch
                              └─ execution: Kalshi order client
                                          │
                                          ▼
                              Logs, alerts, P&L records (dashboard later)
```

## 6. Model specification (v0 baseline)

### Layer 1: statistical distribution

Notation: S is the current BRTI value (or proxy), τ is seconds until settlement, w = 60 seconds is the averaging window, and σ is the forecast volatility of log returns per √second over the remaining interval.

**Before the averaging window starts (τ ≥ w).** For a random walk, the 60-second average has the same variance as a single price at an effective horizon of τ_eff = τ − 2w/3 = τ − 40 seconds. So

`P(YES) ≈ F( ln(S/K) / (σ · √τ_eff) )`

where F is the standard normal CDF, or a Student-t CDF rescaled to unit variance to capture fat tails. Drift and the −σ²/2 lognormal term are negligible at hourly horizons but should still be in the code.

**Inside the window (τ < w).** Part of the average is already locked in. If the prints observed so far sum to Σ_obs, the expected average is `(Σ_obs + τ·S) / w`, and the remaining uncertainty has variance of about `S² σ² τ³ / (3 w²)`. Then `P(YES) ≈ F( (E[A] − K) / sd(A) )`. This needs the actual index prints during the window, so its accuracy depends on the BTC data source (Section 12). With 15 seconds left and volatility near 50% annualized, sd(A) is only about $2–3, so a few dollars of proxy error can dominate the answer. Experiment E3 tests this in shadow mode before any live use.

**Volatility forecast.** Start with an exponentially weighted average of 1-minute realized variance. Then move to a HAR-style model combining realized volatility over the last hour, day, and week, multiplied by time-of-day seasonality factors. Fit the Student-t tail parameter on standardized residuals. Finally, fit a volatility scale factor that minimizes log loss on settled events.

**Volume-clock variant (E5).** Instead of measuring remaining time in seconds, measure it in expected BTC trading volume, so a busy 10 minutes counts for more than a quiet 10 minutes. This needs a forecast of volume over the remaining interval, since realized volume is known only up to now. It replaces the clock in τ_eff and is kept only if calibration beats the ordinary clock with time-of-day factors.

### Layer 2: market blend and ML corrections

From the ladder's mid prices, compute the market-implied distribution: differencing adjacent strikes gives bucket probabilities, and fitting a curve gives the market's center and width. Blend model and market per strike with `logit(p) = a·logit(p_model) + b·logit(p_market) + c`, with a, b, c fitted walk-forward on log loss. The blend weight needs care, since too much weight on the market leaves no room for edge.

**Varying blend weights (E6).** A second version lets a, b, and c depend on a few inputs: time left, strike distance (z), disagreement between BTC exchanges, and one-sided order flow on Kalshi. Start with simple forms, such as separate weights per time-left bucket or a few interaction terms, not a flexible model. It is kept only if walk-forward log loss beats the fixed blend.

ML candidates, each kept only if it beats Layer 1 out of sample: predicting next-interval volatility from order-flow features, funding rates, time of day, or options-implied volatility; and learning a correction to the Layer 1 probability. Gradient-boosted trees with probabilistic or quantile outputs are the default choice (the lightgbm or xgboost R packages).

### Layer 3: decision rules

For each strike, compute the edge for YES and NO at executable prices, with every edge stated net of fees. Then choose between taking now and resting an order:

`value_take = edge at the current ask, after the taker fee`

`value_rest = P(fill) × (edge_if_filled + average move after fills)`

The average move after fills is usually negative, because resting orders tend to fill when the price is moving against them (adverse selection). Resting orders pay no fee on KXBTCD. An unfilled resting order is not worth zero, since the bot can still take later if the edge remains, so `value_rest` slightly understates resting.

Example: taking is worth 1.25¢. A resting bid has 5¢ of edge if filled and a 40% chance to fill. If the average move after fills is −3¢, resting is worth 0.4 × 2¢ = 0.8¢, so take. If it is −1¢, resting is worth 0.4 × 4¢ = 1.6¢, so rest.

P(fill) and the post-fill move come from E2. Trade when the better of the two values exceeds a buffer. Size with fractional Kelly, subject to the limits in Section 8.

### Data sanity checks (all layers)

On a "greater" ladder, mid prices must not increase as strikes rise. A violation means stale quotes or a crossed book, not an opportunity: halt rather than trade. Also halt on stale BTC data, WebSocket sequence gaps, or unexplained large model-versus-market disagreement.

## 7. Evaluation and backtesting principles

**The event is the unit of independence.** All strikes in an event settle on the same number, so they count as roughly one observation. Use standard errors clustered by event.

**Sample size.** A binary payoff near 50¢ has a standard deviation of about 50¢, so detecting a 2¢ edge at about two standard errors takes roughly 2,500 independent events. That is three to four months of hourly events, or years of daily events. Historical candles and trades can extend the backtest back in time at lower fidelity; recorded depth covers the recent period at full fidelity.

**Walk-forward only.** Fit on the past, test on the next block, roll forward. No parameter, including volatility seasonality estimates, may be fitted on data from the test period. Use the timestamp at which data was known, not when it settled.

**Scoring.** Primary metrics are log loss and Brier score, compared against the market mid at the same moments. Calibration plots are broken down by probability bucket and by time to settlement.

**Realistic fills.** Taker fills happen at the recorded ask, limited by recorded depth. Resting orders fill only when recorded trades show the price was traded through. Charge the fee in force on each date.

**Regimes.** The test period must include quiet stretches, sharp selloffs, weekends, and holidays. Report results per regime, not only in aggregate.

**Independence of the judge.** The backtesting chat owns the evaluation harness, separate from the model chat, so the code grading a model isn't tuned alongside it.

## 8. Risk management principles

**Correlation across the ladder.** Positions on different strikes of the same event are one bet on one number. Measure risk as the P&L across a grid of possible settlement values, not per contract.

**Sizing.** Fractional Kelly on model edge, starting at a quarter Kelly or less, with hard caps.

**Limits (values to be set in the risk chat):** maximum loss per event, maximum open exposure across all events, daily loss stop, and maximum order size relative to displayed depth.

**Automatic halts:** stale BTC feed beyond a set number of seconds, Kalshi WebSocket disconnect or sequence gap, ladder monotonicity violation, model-versus-market disagreement beyond a threshold, or repeated order rejections.

**Kill switch:** cancel all resting orders, block new orders, and send an alert. It must be triggerable manually and automatically.

## 9. Experiments

These six experiments come from the Inspiration chat, combining a market microstructure course (MMM) and a crypto liquidity course (W). None has been tested yet. Each one drives a specific decision, and the run order below follows how much data and infrastructure each needs.

| ID | Idea (source lessons) | Phase | Owner chats | Decision it drives |
|---|---|---|---|---|
| E1 | Kalshi catch-up delay (MMM L3 + W3) | 0 | Data sources, Backtesting | Whether to trade near the money and build for speed (Decisions 4, 10) |
| E3 | Locked-in settlement average (MMM L4 + W2) | 1, shadow only | Model, Data sources | Whether to trade in the final 60 seconds |
| E5 | Volume clock (MMM L7 + W2) | 1–2 | Model | Which clock Layer 1 uses |
| E6 | Varying trust in the market (MMM L9 + W2) | 1–2 | Model | Fixed or varying blend weights in Layer 2 |
| E2 | Take vs. rest (MMM L7 + W4) | 2–4 | Trading mechanisms, Backtesting | The Layer 3 order-type rule |
| E4 | Ladder shape (MMM L5 + W3) | 2 | Model, Backtesting | Whether to run a relative-value strategy across strikes |

Every experiment follows the evaluation rules in Section 7: walk-forward, event-clustered errors, and buckets and thresholds fixed before looking at results, with the most recent weeks held out for a final check.

### E1 — Kalshi catch-up delay (full spec)

**Question.** After BTC moves, how much of the model's price change shows up in the Kalshi mid after 1, 5, 10, and 30 seconds? And at our own reaction time, is the remaining mispricing larger than the taker fee plus half the spread?

**Why it matters.** Near the money, the contract price barely depends on volatility, so speed is the only plausible edge there (Section 2). If Kalshi catches up faster than we can react, near-the-money speed trading is dropped before any order logic is written.

For scale, at about 50% annualized volatility and 30 minutes to settlement, a near-the-money contract moves about 0.2¢ per $1 of BTC. Beating the 1.75¢ taker fee plus half the spread then takes roughly an $11 move that Kalshi hasn't priced yet. With 5 minutes left, it takes only about $4.

**Data and recorder requirements.**

| Requirement | Detail |
|---|---|
| Kalshi data | `orderbook_delta`, `ticker`, and `trade` for every open KXBTCD market, with sequence numbers checked |
| BTC data | Trades and top of book from several exchanges that feed BRTI (constituent list confirmed in the Data sources chat), not just one |
| Timestamps | Every message stores a local receive timestamp in nanoseconds next to the exchange's own timestamp. All feeds are recorded on one machine, so receive times are directly comparable. |
| Clock sync | The machine's clock is kept synced (for example with chrony), and the measured clock offset is logged |
| Reaction time | Measure the time from receiving a BTC message to Kalshi acknowledging an order: order acknowledgments on demo, plus round-trip times of harmless read requests to production. Record the median and 95th percentile. Confirm with real order acknowledgments in Phases 3–4. |

**Method.**

1. *Find BTC moves.* Flag times when the BTC proxy moves by at least X dollars within Y seconds, using a grid fixed in advance (for example $5, $10, and $20 within 1 to 5 seconds).
2. *Compute the model's change.* At each move's receive time t0, compute Δmodel for every live strike: the Layer 1 probability after the move minus before it, holding volatility fixed.
3. *Measure the catch-up curve.* Record the change in the Kalshi mid at t0 + 1, 5, 10, and 30 seconds (and at sub-second steps if the data allows). The catch-up ratio is Δmid / Δmodel.
4. *Test tradability at our reaction time r.* Using recorded asks and depth at t0 + r, would a taker order have had positive edge after the fee? Count only size actually available at that price.
5. *Check whether the move held.* Compare each hypothetical entry with the mid 30 and 60 seconds later, and with the settlement outcome. Moves that reverse within seconds, such as one exchange glitching, would show up as losses.
6. *Break results down* by time to settlement (0–5, 5–15, 15–30, 30–60 minutes), strike distance z, move size and direction, time of day, and book depth.

**Metrics.** The catch-up curve (median and spread of the catch-up ratio at each delay, per bucket); the share of moves that leave a tradable gap at our reaction time; average net cents per hypothetical trade and per day; and the 30-second markout.

**Decision rule.**

| Result | Action |
|---|---|
| **Go:** in at least one bucket, hypothetical taker trades at our 95th-percentile reaction time earn positive average net edge after fees and spread, with an event-clustered confidence interval above zero, often enough to matter | Keep near-the-money strikes in the starting slice; prioritize low-latency hosting; run E2 next |
| **No-go:** the gap closes before our reaction time, or net edge is zero or negative | Drop near-the-money speed trading; move the starting slice to middle and far strikes (E4, E5, E6, Section 3.5 bias); deprioritize low-latency hosting |
| **Unclear** | Report how much faster we would need to be to turn positive, and rerun with more data or after a hosting change |

The result goes into the Decision Log.

**Pitfalls.** The Kalshi mid can change because makers move quotes, not only because trades happen, and with wide spreads the mid is noisy; a depth-weighted mid may be better. The BTC proxy may itself lead or lag BRTI. Big moves cluster in volatile periods, so results must be reported per regime. Displayed asks can be tiny. Testing many buckets invites false positives, so buckets are fixed in advance and the last weeks are held out.

**Duration.** At least 2 weeks of recorded data, within Phase 0.

### E2 — Take vs. rest

Tests the Layer 3 rule (`value_rest = P(fill) × (edge_if_filled + average move after fills)` against `value_take`). P(fill) and the post-fill move are first estimated from recorded trades in the backtest, by asking how often the price traded through a given resting level and what happened next. Our own fills are the real test, so the estimates are confirmed on demo and in small live trading. The rule is kept if predicted values match realized values.

### E3 — Locked-in settlement average (shadow only)

Example: with 15 seconds left, the first 45 seconds averaged $20 above the strike, and BTC drops to $40 below it. If it stays there, the final average is (45 × $20 − 15 × $40) / 60 = $5 above the strike. Traders who price off spot alone would misprice this. The test compares the in-window formula (Section 6) with market prices in the final 60 seconds, without placing orders. The model's own uncertainty there is only about $2–3, so a few dollars of proxy error can flip the answer. Also, whoever trades against us in the final seconds is disproportionately likely to have the licensed BRTI feed. Live use is considered only if measured proxy error is small compared with the gaps found and the shadow edge holds up. Confirm first whether orders are accepted right up to the settlement time (Section 12).

### E4 — Ladder shape

Convert each strike's mid into an implied volatility, fit a smooth curve across the ladder, and flag strikes far from it. Buy the cheap side and pair it with the opposite side of a neighboring strike, which cancels some BTC exposure. Exclude near-the-money strikes, where implied volatility is unstable, and deep-tail strikes priced at 1–3¢, where the 1¢ tick makes it noisy. Before acting, require real depth behind the quote and a gap that persists, since an outlier can just be a stale quote. Costs include two fees and two spreads. This needs no speed, so it becomes a leading candidate if E1 is a no-go.

### E5 — Volume clock

Specified in Section 6 (Layer 1). Kept only if walk-forward calibration beats the ordinary clock with time-of-day factors.

### E6 — Varying trust in the market

Specified in Section 6 (Layer 2). Kept only if walk-forward log loss beats the fixed blend.

## 10. Workstreams and chat map

| Chat | Scope | First deliverables |
|---|---|---|
| Brainstorming | Overall plan and cross-cutting decisions | This document |
| Inspiration | Lessons, papers, reference projects | Reading list: binary option pricing, volatility forecasting (GARCH, HAR), prediction-market microstructure |
| Data sources | BTC spot data (BRTI license vs. proxy), Kalshi market data, optional options-implied volatility and funding rates | Recorder specification; proxy error measured against `expiration_value` |
| Model refinement | Layers 1 and 2 | Baseline model, volatility forecaster, calibration report against the market |
| Backtesting & evaluation *(new)* | Independent scoring and simulation | Walk-forward harness, fill simulator, scorecard |
| Risk & sizing *(new)* | Limits, Kelly sizing, halts | Risk configuration; scenario P&L across the ladder |
| Trading mechanisms | Kalshi execution, order logic, maker vs. taker | Demo-environment order client; order state machine |
| Infrastructure & ops *(new)* | Hosting, monitoring, secrets, deployment | Hosting choice, logging and alerting, API key management |
| Dashboard *(last)* | Visualization | — |

## 11. Phases and exit gates

| Phase | Work | Exit gate |
|---|---|---|
| 0. Data collection | Recorder for all KXBTCD events (order books, trades, ticker, lifecycle); BTC feeds from several exchanges; nanosecond receive timestamps, clock sync, and reaction-time measurement (E1 requirements); nightly backfill of settled markets including `expiration_value`; E1 analysis | At least 2 weeks of continuous, gap-checked data; proxy-vs-BRTI error measured; E1 go/no-go recorded in the Decision Log |
| 1. Baseline model | Layer 1 plus market-implied distribution; E3 in shadow mode; E5 and E6 as variants | Walk-forward calibration acceptable; log loss compared with market mid |
| 2. Backtest | Full simulator with fills, fees, and risk rules; E2 estimates from recorded trades; E4 | Positive net edge with an event-clustered confidence interval above zero; holds across regimes |
| 3. Paper / demo trading | Live engine on demo or a paper ledger against production data; E2 checked against demo fills | At least 4 weeks; results consistent with the backtest |
| 4. Small live | Real money under hard limits | Results within the expected range; no operational incidents |
| 5. Expand | Longer horizons (daily 5pm ladder), more strikes, possibly other assets | Each new slice repeats the gates |

## 12. Open questions

1. **BTC price source:** license BRTI, or approximate it from constituent-exchange feeds? Decide after measuring proxy error against `expiration_value`.
2. **Recorder timing:** the recorder is planned in C++, since R isn't well suited to a long-running, always-on WebSocket service. If the C++ recorder will take more than a week or two, a scheduled R script that snapshots order books and trades over REST can run as a stopgap so no data is lost in the meantime.
3. **Hosting:** where the engine runs and its latency to Kalshi. Low-latency hosting matters only if E1 finds a tradable delay.
4. **Capital and risk tolerance:** starting bankroll, loss limits.
5. **Options-implied volatility:** whether to use Deribit, CME, or IBIT options data as an input.
6. **The final 60 seconds:** how to price inside the averaging window without direct BRTI prints (tested in E3).
7. **Tax and account checks:** tax treatment of event contracts is not simple; consult a tax professional before scaling.
8. **Trading near settlement:** confirm whether KXBTCD markets accept orders right up to the settlement time, or close earlier (affects E3).

## 13. Proposed repository layout

```
kalshi-btc/
  pricing_core/   C++ library: distributions and strike probabilities
    rpkg/         R package wrapping pricing_core through Rcpp
  engine/         C++ live engine: feeds, order books, strategy, risk, execution
  recorder/       C++ market data recorder (Kalshi + BTC feeds) writing Parquet
  research/       R scripts and Quarto notebooks: volatility models, calibration
  backtest/       R walk-forward harness and fill simulator, calling pricing_core via rpkg
  config/         Risk limits and strategy parameters (no secrets in the repo)
  docs/           This plan, decision log, runbooks
```

## 14. Glossary

| Term | Meaning |
|---|---|
| Series / event / market | Kalshi hierarchy: KXBTCD / one settlement time / one strike |
| Strike (`floor_strike`) | The level the settlement average must exceed for YES |
| BRTI | CF Benchmarks' Bitcoin Real-Time Index, the settlement source |
| Settlement average | Simple average of 60 one-second BRTI prints before the settlement time |
| Mid | Midpoint of best bid and best ask |
| Maker / taker | Resting order that waits on the book / order that fills immediately against it |
| Log loss, Brier score | Scores for probability forecasts; lower is better |
| Calibration | Whether events forecast at X% happen about X% of the time |
| Fractional Kelly | Bet sizing at a fraction of the growth-optimal Kelly amount, to reduce risk |
| Walk-forward | Testing that only ever uses past data to predict the next period |
| Near the money / z | How far the strike is from the current price, in standard deviations of the remaining move |
| Implied volatility | The volatility that makes the model's price equal a strike's market price |
| Adverse selection | The tendency of resting orders to fill when the price is moving against them |
| Markout | How the price moved some seconds after a trade, used to judge whether the trade was well timed |
| Catch-up ratio | The share of the model's price change that has appeared in the Kalshi mid after a given delay (E1) |

## 15. Sources (checked December 2026)

Kalshi API documentation (docs.kalshi.com): markets, WebSocket quick start, historical data. Kalshi fee schedule, effective July 7, 2026, and third-party fee analyses from December 2026 confirming KXBTCD has no maker fee. CF Benchmarks implied weekly Bitcoin report, December 2, 2026. Settlement-rule summaries for KXBTCD (predictionmarketspicks.com, ticker-tracker.com). Turbine, "Automating strike ladders on Kalshi" (August 2026). kalshibtc open-source project on GitHub. Experiments E1–E6: Inspiration chat, from the market microstructure (MMM) and crypto liquidity (W) courses.