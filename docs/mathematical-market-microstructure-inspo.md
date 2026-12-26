# Kalshi BTC Trading Bot — Project Plan

**Last updated:** December 25, 2026 · **Owner chat:** Brainstorming

This is the shared reference for every chat in this project. When a chat makes a decision that changes something here, record it in the Decision Log (Section 4) and update the relevant section. Nothing in this document is financial advice.

**This revision:** additions marked **[Proposed P#]** are not approved yet (see Section 4). The sample-size figures in Section 7 are corrected directly.

---

## 1. Goal

Build an automated system that trades Kalshi's KXBTCD ("Bitcoin price above/below") contracts. For every strike in an event, the system estimates the probability that BTC settles above that strike, compares it with the market's prices, and trades only where the difference exceeds fees, spread, and a safety buffer.

## 2. Core framing

The model does not predict BTC's price. It produces a **probability distribution for the settlement value** at a given time, and from that, P(settlement > K) for every strike K. Each contract is effectively a cash-or-nothing binary option, and the project borrows its thinking from options pricing.

This has three consequences that apply to every workstream. First, models are scored with probabilistic metrics (log loss, Brier score, calibration), never with "accuracy." Second, the benchmark is the market's own implied probability, not a coin flip; published evidence (Section 3.5) shows the market is a strong forecaster, so beating it is the bar. Third, the market's strike ladder is also an input: it reveals the market's own distribution (its center and width), and most trades come from disagreeing with one of those two things — for example, believing the true spread of outcomes is wider than the market prices, or seeing spot move before the book catches up.

The trade condition, for buying YES at ask price `a`: `edge = p_model − a − fee(a)`, and trade only if `edge > buffer`. For NO, compare `1 − p_model` against the NO ask the same way. Resting (maker) orders pay no fee on KXBTCD but must be discounted for the chance of not filling and for being filled mostly when the price is moving against you.

## 3. Market facts (verified December 2026 — re-check before relying on them)

### 3.1 Structure

Kalshi organizes contracts as **series → event → market**. The series is KXBTCD. An event is one settlement time (for example, `KXBTCD-26DEC2515` for December 25, 2026 at 3pm ET). A market is one strike within that event ("$49,400 or above"). KXBTCD markets use `strike_type: "greater"` with a `floor_strike` and no cap, so the ladder as a whole is a cumulative distribution. Kalshi runs hourly events as well as a daily 5pm ET ladder. A parallel series, KXBTC, lists "between $X and $Y" buckets, but it trades far less volume; we use KXBTCD and build buckets synthetically if needed.

Implementation rules: never parse strikes out of ticker strings (read `floor_strike` and `strike_type`); subscribe to the `market_lifecycle_v2` channel because strikes can change after listing; always paginate `/markets` (default page 100, max 1,000) so long ladders aren't silently truncated; and respect each market's `open_time`, since an event can exist before its ladder is tradeable.

### 3.2 Settlement

A KXBTCD market resolves YES if the **simple average of the 60 one-second prints of CF Benchmarks' Bitcoin Real-Time Index (BRTI)** in the minute before the settlement time is above the strike (check `strike_type` for exact boundary handling). No single exchange's price matters. Live second-by-second BRTI is a licensed feed, so whether to license it or approximate it with constituent-exchange data is an open question (Section 11). Settled markets report the actual settlement average in `expiration_value`, which gives free ground truth for every past event and a way to measure how far any proxy drifts from the real index.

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
| 3 | The market's price is both the benchmark and a blend input. | The market is a strong forecaster; blending also limits large bets when the model disagrees wildly. | Dec 25, 2026 |
| 4 | Starting slice: KXBTCD hourly events, last ~60 minutes before settlement, near-the-money strikes with real liquidity. | Roughly 24 settlements a day gives the fastest path to a trustworthy evaluation. | Dec 25, 2026 |
| 5 | Record every KXBTCD event and strike continuously from day one. | Kalshi provides no historical order books. | Dec 25, 2026 |
| 6 | Stack: C++ for the live engine and the recorder; R for all research (data analysis, volatility models, backtesting, ML); data stored as Parquet. No Python. | R has the strongest time-series and volatility tooling (rugarch, highfrequency) and connects cleanly to C++ through Rcpp. One research language avoids duplicate model implementations. Revised from Python on Dec 25, 2026. | Dec 25, 2026 |
| 7 | The pricing core is written once in C++ and called from R through Rcpp, packaged as an R package. | Backtest and live trading must run identical pricing code. | Dec 25, 2026 |
| 8 | Short model lookback, long backtest. | How much history the model reads is a separate question from how many events are needed to judge it. | Dec 25, 2026 |
| 9 | Dashboard is built last. | Not needed until the system trades. | Dec 25, 2026 |

### Proposed, awaiting approval

Once approved, move an item into the table above with its date.

| # | Proposal | Rationale | Section |
|---|---|---|---|
| P1 | Store source and local receive timestamps on every message, with a synced clock. Check the recorded book against periodic REST snapshots. | Lead-lag can't be measured later without timestamps. Sequence checks alone may miss a book-building error. | 5, 10 |
| P2 | Start the R snapshot stopgap now. | Unrecorded depth can't be recovered. | 11 |
| P3 | Halt on crossed quotes across strikes; only flag mid inversions. | Wide spreads alone can invert mids. | 6, 8 |
| P4 | Blend weights non-negative and shared across strikes; downweight wide-spread mids. | Limits overfitting and noisy inputs. | 6 |
| P5 | Solve Kelly jointly over the settlement grid. | Strikes in one event are one bet. | 8 |
| P6 | Demo tests order handling; a paper ledger on production data judges performance. | Demo fills and prices may not reflect production. | 10 |
| P7 | Flag scheduled releases, let tail thickness vary with time to settlement, add proxy error to variance, and open no trades in the final minute until that error is measured. | These are risks the v0 model doesn't capture. | 6 |
| P8 | Score at fixed times, simulate latency, keep a final holdout, log every variant, and decompose each trade. | Protects against a lucky or unrealistic backtest. | 7 |
| P9 | Phase 1 needs a pass/fail gate against the market mid. | "Compared with" allows a model that loses to move forward. | 10 |
| P10 | Resting orders carry an expiry, and post-fill fair value is measured before relying on maker orders. | Protects against a dead process and adverse selection. | 6, 8 |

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

**[Proposed P1] Recorder requirements:** each message keeps the source timestamp (where provided) and the local receive time, with the host clock synced by NTP or similar. The local book is periodically compared with a REST snapshot, allowing for timing differences, and mismatches are logged.

## 6. Model specification (v0 baseline)

### Layer 1: statistical distribution

Notation: S is the current BRTI value (or proxy), τ is seconds until settlement, w = 60 seconds is the averaging window, and σ is the forecast volatility of log returns per √second over the remaining interval.

**Before the averaging window starts (τ ≥ w).** For a random walk, the 60-second average has the same variance as a single price at an effective horizon of τ_eff = τ − 2w/3 = τ − 40 seconds. So

`P(YES) ≈ F( ln(S/K) / (σ · √τ_eff) )`

where F is the standard normal CDF, or a Student-t CDF rescaled to unit variance to capture fat tails. Drift and the −σ²/2 lognormal term are negligible at hourly horizons but should still be in the code.

**Inside the window (τ < w).** Part of the average is already locked in. If the prints observed so far sum to Σ_obs, the expected average is `(Σ_obs + τ·S) / w`, and the remaining uncertainty has variance of about `S² σ² τ³ / (3 w²)`. Then `P(YES) ≈ F( (E[A] − K) / sd(A) )`. This needs the actual index prints during the window, so its accuracy depends on the BTC data source (Section 11).

**Volatility forecast.** Start with an exponentially weighted average of 1-minute realized variance. Then move to a HAR-style model combining realized volatility over the last hour, day, and week, multiplied by time-of-day seasonality factors. Fit the Student-t tail parameter on standardized residuals. Finally, fit a volatility scale factor that minimizes log loss on settled events.

**[Proposed P7] Additions:**
- Flag scheduled releases (CPI, jobs, FOMC), which time-of-day factors alone will miss.
- Let the Student-t tail parameter vary with time to settlement.
- When using a BTC proxy, measure its bias and error against `expiration_value`, correct the bias, and add the error variance to the settlement variance.
- Open no new trades inside the final minute until that error is measured.

### Layer 2: market blend and ML corrections

From the ladder's mid prices, compute the market-implied distribution: differencing adjacent strikes gives bucket probabilities, and fitting a curve gives the market's center and width. Blend model and market per strike with `logit(p) = a·logit(p_model) + b·logit(p_market) + c`, with a, b, c fitted walk-forward on log loss. The blend weight needs care, since too much weight on the market leaves no room for edge.

**[Proposed P4]** Constrain a and b to be non-negative, share a, b and c across strikes, and downweight mids from wide spreads.

ML candidates, each kept only if it beats Layer 1 out of sample: predicting next-interval volatility from order-flow features, funding rates, time of day, or options-implied volatility; and learning a correction to the Layer 1 probability. Gradient-boosted trees with probabilistic or quantile outputs are the default choice (the lightgbm or xgboost R packages).

### Layer 3: decision rules

For each strike, compute the edge for YES and NO at executable prices, including the taker fee (or zero fee for resting orders, discounted for fill probability and adverse selection). Trade when edge exceeds a buffer. Size with fractional Kelly, subject to the limits in Section 8.

**[Proposed P10]** Before relying on resting orders, measure how fair value moves after fills (for example, a few seconds and a few minutes later). Zero maker fees don't help if fills mostly happen when the quote is wrong.

### Data sanity checks (all layers)

On a "greater" ladder, mid prices must not increase as strikes rise. A violation means stale quotes or a crossed book, not an opportunity: halt rather than trade. Also halt on stale BTC data, WebSocket sequence gaps, or unexplained large model-versus-market disagreement.

**[Proposed P3]** Replace the mid-price halt: halt when a higher strike's best YES bid exceeds a lower strike's best YES ask, and only flag mid inversions.

## 7. Evaluation and backtesting principles

**The event is the unit of independence.** All strikes in an event settle on the same number, so they count as roughly one observation. Use standard errors clustered by event.

**Sample size.** A binary payoff near 50¢ has a standard deviation of about 50¢. With 2,500 independent events, a true 2¢ edge has only about a 50% chance of clearing two standard errors. For about an 80% chance, plan on roughly 4,900 events. That is about 7 months if every hourly event produces a trade, longer if many don't, or more than a decade of daily events. Historical candles and trades can extend the backtest back in time at lower fidelity; recorded depth covers the recent period at full fidelity.

**Walk-forward only.** Fit on the past, test on the next block, roll forward. No parameter, including volatility seasonality estimates, may be fitted on data from the test period. Use the timestamp at which data was known, not when it settled.

**Scoring.** Primary metrics are log loss and Brier score, compared against the market mid at the same moments. Calibration plots are broken down by probability bucket and by time to settlement.

**Realistic fills.** Taker fills happen at the recorded ask, limited by recorded depth. Resting orders fill only when recorded trades show the price was traded through. Charge the fee in force on each date.

**Regimes.** The test period must include quiet stretches, sharp selloffs, weekends, and holidays. Report results per regime, not only in aggregate.

**Independence of the judge.** The backtesting chat owns the evaluation harness, separate from the model chat, so the code grading a model isn't tuned alongside it.

**[Proposed P8] Additional rules:**
- Score at fixed times before settlement (for example 45, 30, 15 and 5 minutes).
- Add order latency to simulated fills.
- Keep a final holdout period untouched until the end.
- Log every model variant tried, since testing many makes a lucky result likely.
- For each YES trade held to settlement (settlement = 1 or 0), split profit per contract into `(settlement − p) + (p − mid) + (mid − fill) − fee`: forecast error and luck, claimed edge, execution, and fee. Mirror this for NO.

## 8. Risk management principles

**Correlation across the ladder.** Positions on different strikes of the same event are one bet on one number. Measure risk as the P&L across a grid of possible settlement values, not per contract.

**Sizing.** Fractional Kelly on model edge, starting at a quarter Kelly or less, with hard caps. **[Proposed P5]** Solve Kelly jointly over the settlement grid, including existing positions, not strike by strike.

**Limits (values to be set in the risk chat):** maximum loss per event, maximum open exposure across all events, daily loss stop, and maximum order size relative to displayed depth.

**Automatic halts:** stale BTC feed beyond a set number of seconds, Kalshi WebSocket disconnect or sequence gap, ladder monotonicity violation (see P3), model-versus-market disagreement beyond a threshold, or repeated order rejections.

**Kill switch:** cancel all resting orders, block new orders, and send an alert. It must be triggerable manually and automatically.

**[Proposed P10] Order expiry:** set an expiration time on every resting order (confirm the current API field), so orders lapse even if the process or connection dies and the kill switch can't run.

## 9. Workstreams and chat map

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

## 10. Phases and exit gates

| Phase | Work | Exit gate |
|---|---|---|
| 0. Data collection | Recorder for all KXBTCD events (order books, trades, ticker, lifecycle); BTC spot feed(s); nightly backfill of settled markets including `expiration_value` | At least 2 weeks of continuous, gap-checked data; proxy-vs-BRTI error measured |
| 1. Baseline model | Layer 1 plus market-implied distribution | Walk-forward calibration acceptable; log loss compared with market mid |
| 2. Backtest | Full simulator with fills, fees, and risk rules | Positive net edge with an event-clustered confidence interval above zero; holds across regimes |
| 3. Paper / demo trading | Live engine on demo or a paper ledger against production data | At least 4 weeks; results consistent with the backtest |
| 4. Small live | Real money under hard limits | Results within the expected range; no operational incidents |
| 5. Expand | Longer horizons (daily 5pm ladder), more strikes, possibly other assets | Each new slice repeats the gates |

**[Proposed P1]** Add to the Phase 0 gate: both timestamps recorded, and book checks against REST snapshots passing.

**[Proposed P6]** In Phase 3, use demo to test order handling and a paper ledger on production data to judge performance. Run both.

**[Proposed P9]** Phase 1 passes only if the blended model beats the market mid on out-of-sample log loss, with an event-clustered confidence interval on the difference that excludes zero. Two weeks of recordings may be too few to show this, so extend the sample with historical candles. If it fails, stop and rethink before building the engine.

## 11. Open questions

1. **BTC price source:** license BRTI, or approximate it from constituent-exchange feeds? Decide after measuring proxy error against `expiration_value`.
2. **Recorder timing:** the recorder is planned in C++, since R isn't well suited to a long-running, always-on WebSocket service. If the C++ recorder will take more than a week or two, a scheduled R script that snapshots order books and trades over REST can run as a stopgap so no data is lost in the meantime. **[Proposed P2]** Start the stopgap now.
3. **Hosting:** where the engine runs and its latency to Kalshi.
4. **Capital and risk tolerance:** starting bankroll, loss limits.
5. **Options-implied volatility:** whether to use Deribit, CME, or IBIT options data as an input.
6. **The final 60 seconds:** how to price inside the averaging window without direct BRTI prints.
7. **Tax and account checks:** tax treatment of event contracts is not simple; consult a tax professional before scaling.
8. **Tradeable events:** what share of hourly events have near-the-money quotes good enough to trade? This sets how long the evaluation takes.

## 12. Proposed repository layout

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

## 13. Glossary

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

## 14. Sources (checked December 2026)

Kalshi API documentation (docs.kalshi.com): markets, WebSocket quick start, historical data. Kalshi fee schedule, effective July 7, 2026, and third-party fee analyses from December 2026 confirming KXBTCD has no maker fee. CF Benchmarks implied weekly Bitcoin report, December 2, 2026. Settlement-rule summaries for KXBTCD (predictionmarketspicks.com, ticker-tracker.com). Turbine, "Automating strike ladders on Kalshi" (August 2026). kalshibtc open-source project on GitHub.
