# Kalshi BTC Trading Bot — Project Plan

**Last updated:** December 25, 2026 · **Owner chat:** Brainstorming (Sections 6–7 from Model refinement)

**This version** merges the three earlier plans: `docs/PLAN.md`, `MODEL-FRAMEWORK.md` (the base, being the most recent), and the revision with proposals P1–P10 saved as `docs/mathematical-market-microstructure-inspo.md`. P1–P10 are now Decisions 22–31. Where versions conflicted, Section 16 records which one was kept.

This is the shared reference for every chat in this project. When a chat makes a decision that changes something here, record it in the Decision Log (Section 4) and update the relevant section. Nothing in this document is financial advice.

---

## 1. Goal

Build an automated system that trades Kalshi's KXBTCD ("Bitcoin price above/below") contracts **on our own model's prediction of where BTC will be at a given time** (Decision 41). The model produces a probability distribution for the settlement price and decides by itself whether to buy each contract. If the market asks whether BTC will be above X at 1pm and we predict it will be below, the system buys NO. If we predict above, it buys YES.

Finding contracts that Kalshi has mispriced for other reasons, such as slow updates or volatility errors, is a bonus to take where possible. It is not the purpose of the project.

## 2. Core framing

Each prediction becomes a **probability distribution for the settlement value** at a given time, centered on where we think BTC will be. That gives P(settlement > K) for every strike K, so one view of BTC prices every contract. Each contract is effectively a cash-or-nothing binary option, and the project borrows its thinking from options pricing.

This has three consequences that apply to every workstream. First, models are scored with probabilistic metrics (log loss, Brier score, calibration), never with "accuracy." Second, the benchmark is the market's own implied probability, not a coin flip; published evidence (Section 3.5) shows the market is a strong forecaster, so beating it is the bar. Third, the market's strike ladder is also an input: it reveals the market's own distribution (its center and width). The main reason to trade is disagreeing with its center, because we predict BTC will end higher or lower. Disagreeing with its width is a secondary reason.

The trade condition, for buying YES at ask price `a`: `edge = p_model − a − fee(a)`, and trade only if `edge > buffer`. For NO, compare `1 − p_model` against the NO ask the same way. Resting (maker) orders pay no fee on KXBTCD but must be discounted for the chance of not filling and for being filled mostly when the price is moving against you; the exact take-versus-rest rule is in Section 6.10.

**The price still matters.** Predicting "below X" is not enough to buy NO. If we are 60% sure and NO costs 75¢, we would be right more often than not and still lose about 15¢ per contract on average. So every trade needs our probability to exceed its cost. This is the break-even rule, not a hunt for mispricings.

**Buying NO and selling YES are the same position.** Both win if BTC ends at or below the strike. Doing both doubles the size of one bet, so the system picks whichever is cheaper. Selling YES is only different when closing YES contracts already held.

**"At 1pm", not "by 1pm".** These contracts settle on the average over the final minute. Touching the price earlier in the hour does not count.

### Edge map: where each kind of edge would come from

A binary contract's sensitivity to volatility depends on how far the strike is from the current price. Measure that distance in standard deviations of the remaining move, `z = (E[A] − K) / sd(A)` (Section 6.1). Before the averaging window opens, this equals `ln(S/K) / (σ·√τ_eff)` to first order. A binary's sensitivity to log volatility is proportional to |z|·φ(z), where φ is the standard normal density. It is zero right at the money (the contract is worth about 50¢ whether volatility is high or low), peaks at |z| = 1, and falls to half its peak near |z| ≈ 0.3 and |z| ≈ 2. That gives a map of where to look for edge. Each row depends on one component of the Layer 1 model (Section 6):

| Strike position | What moves the price | Model component | Plausible edge | Experiments |
|---|---|---|---|---|
| Near the money (\|z\| below ~0.5) | Spot moves; nearly insensitive to volatility | Center | **Direction: predicting where BTC goes (main goal)**; speed: reacting before the order book updates | E7; E1, E2 |
| Middle (\|z\| ~0.5 to 1.5) | Volatility | Width | Better volatility forecasting and timing | E5, E6 |
| Far (\|z\| above ~1.5) | Tail shape and pricing biases | Shape | Structural biases (Section 3.5) and ladder shape | E4 |
| Any strike, final 60 seconds | The partly locked-in settlement average | In-window formula and tracking error | Pricing the locked-in portion correctly | E3 |

Bucket boundaries are rough and are fixed in advance from data. Bucket assignment uses the **market-implied** width (Section 6.8), not the model's, so a strike's bucket does not change when the model changes.

Directional trades pay most near and around the money, so those strikes are part of the starting slice whenever a trade comes from a prediction (Decision 42). Trades that rely only on speed still depend on Experiment E1 (Section 9).

## 3. Market facts (verified December 2026 — re-check before relying on them)

### 3.1 Structure

Kalshi organizes contracts as **series → event → market**. The series is KXBTCD. An event is one settlement time (for example, `KXBTCD-26DEC2515` for December 25, 2026 at 3pm ET). A market is one strike within that event ("$49,400 or above"). KXBTCD markets use `strike_type: "greater"` with a `floor_strike` and no cap, so the ladder as a whole is a cumulative distribution. Kalshi runs hourly events as well as a daily 5pm ET ladder. A parallel series, KXBTC, lists "between $X and $Y" buckets, but it trades far less volume; we use KXBTCD and build buckets synthetically if needed.

Implementation rules: never parse strikes out of ticker strings (read `floor_strike` and `strike_type`); subscribe to the `market_lifecycle_v2` channel because strikes can change after listing; always paginate `/markets` (default page 100, max 1,000) so long ladders aren't silently truncated; and respect each market's `open_time`, since an event can exist before its ladder is tradeable.

### 3.2 Settlement and the index

A KXBTCD market resolves YES if the **simple average of the 60 one-second prints of CF Benchmarks' Bitcoin Real-Time Index (BRTI)** in the minute before the settlement time is above the strike (check `strike_type` for exact boundary handling). No single exchange's price matters. Kalshi's relayed index channel documents its averaging windows as (T−60s, T], excluding the start tick and including the close tick; confirm the same convention in the KXBTCD contract terms, including which sub-second value represents each second. Settled markets report the actual settlement average in `expiration_value`, which gives free ground truth for every past event and a way to measure how far any data source drifts from the real index. If index data is missing at expiration, strikes may resolve NO, a one-sided risk for YES positions (open question 11).

**Getting the index.** BRTI is published every 200 milliseconds. There are three ways to get it:

1. *Kalshi's relay.* Kalshi's WebSocket carries the index to any authenticated connection. The `cfbenchmarks_value` channel sends about one value per second with trailing 60-second averages and, in the final minute before each quarter-hour close, a running average over the current settlement window. Hourly settlements fall on quarter-hour closes, so this running average is the locked-in portion of the settlement directly. The `cfbenchmarks_value_5hz` channel sends up to five values per second for BTC. Historical index values, including intra-second ones, are available through Kalshi's CF Benchmarks REST passthrough, but only for accounts with the appropriate entitlement.
2. *A direct CF Benchmarks license.* Its WebSocket offers BTC at 200-millisecond resolution and requires a licensed API key.
3. *In-house reconstruction.* BRTI's methodology is public. It consolidates the constituent exchanges' order books, applies an order-size cap, and weights the mid price-volume curve with an exponential distribution so prices near the best bid and ask count most. An exchange whose book is too stale is left out; our notes disagree on whether the limit is 30 or 10 seconds (open question 12). Rebuilding it from the constituents' order book feeds can run ahead of the published value.

**Constituents.** As of constituent list version 13.7 (August 24, 2026): Bitstamp, Bullish Exchange, Coinbase, Crypto.com, Gemini, Kraken, and LMAX Digital. itBit was suspended on July 27, 2026. The list changes through a published process; re-check it before relying on it.

Which source (or combination) to use is open question 1 (Section 12), decided by measured tracking error against `expiration_value` (Section 6.5).

### 3.3 Fees

The taker fee is `round_up(0.07 × C × P × (1 − P))`, with P in dollars and C the number of contracts. It peaks at 1.75¢ per contract at a 50¢ price and is 0.63¢ per contract at 10¢ or 90¢. KXBTCD charges **no maker fee**: a resting order that fills pays nothing, and cancelling is free. There is no settlement fee. Scheduled fee changes are published at `GET /series/fee_changes`. Backtests must charge the fee that was in force on each simulated trade's date.

### 3.4 API and hosting

| Topic | Fact | Implication for us |
|---|---|---|
| REST access | Market data (markets, events, trades, candles, order books) is public; orders and portfolio need a signed API key (Ed25519 recommended, RSA-PSS supported). Signature covers timestamp + method + path, excluding the query string. | Kalshi has no official R SDK, but R research only needs public data, so plain REST calls (e.g., the httr2 package) with no key are enough. Signed requests are needed by the C++ recorder and engine, and for the CF Benchmarks passthrough. |
| WebSocket | The handshake must be signed even for public channels. Useful channels: `orderbook_delta` (snapshot then deltas with sequence numbers), `ticker`, `trade`, `market_lifecycle_v2`, `fill`, `user_orders`, `market_positions`, `cfbenchmarks_value`, `cfbenchmarks_value_5hz`. | The recorder needs a key from day one; detect sequence gaps and resnapshot. Record both index channels. |
| Number formats | Prices are fixed-point dollar strings (`*_dollars`), counts are `*_fp` strings. Integer-cent fields were removed in 2026. | Parse as decimals, never floats. Ignore tutorials older than 2026. |
| Order book | Bids only, for YES and NO. | Best YES ask = 1 − best NO bid. |
| Candles | 1-minute, 1-hour, and 1-day bars, each with open, high, low, and close for the YES bid, the YES ask, and the traded price, plus volume and open interest. Historical-tier candles use different field names from live ones. | Months of lower-fidelity history for backtests. Layer 2's pre-recorder fit uses the bid and ask fields, not last-trade prices. One parser per tier. |
| Historical tier | Older data moves to `/historical/*` endpoints after a moving cutoff (`GET /historical/cutoff`). Live endpoints silently omit archived markets. | Backfill scripts must query both tiers and merge by ticker. |
| Past order books | No endpoint returns historical depth. | Depth exists only if we record it. Start recording immediately. |
| Rate limits | Basic tier is roughly 20 reads and 10 writes per second; cancels are cheap; 429 responses carry no Retry-After. | Use WebSocket instead of polling; exponential backoff. |
| Hosting | Third-party measurements (November 2026) place Kalshi's production REST, WebSocket, fill-feed, and FIX hosts in AWS us-east-2 (Ohio). Kalshi also documents FIX sessions, AWS PrivateLink, VPC peering, and lower-latency WebSocket hosts. | Default home for the recorder and engine is us-east-2. Coinbase spot is in US East, a short hop away. |
| Demo environment | Separate servers and separate keys. Demo runs in AWS's Oregon region, not with production. | All execution code runs on demo before production. Demo latency does not represent production latency. |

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
| 4 | Starting slice: KXBTCD hourly events, last ~60 minutes before settlement, strikes with real liquidity. Near-the-money strikes are included when the trade comes from the model's prediction (Decision 42); trades based only on speed also need E1 to find a delay. | Roughly 24 settlements a day gives the fastest path to a trustworthy evaluation. Near the money, speed is the only plausible edge (Section 2 edge map). Revised Dec 25, 2026. | Dec 25, 2026 |
| 5 | Record every KXBTCD event and strike continuously from day one. | Kalshi provides no historical order books. | Dec 25, 2026 |
| 6 | Stack: C++ for the live engine and the recorder; R for all research (data analysis, volatility models, backtesting, ML); data stored as Parquet. No Python. | R has the strongest time-series and volatility tooling (rugarch, highfrequency) and connects cleanly to C++ through Rcpp. One research language avoids duplicate model implementations. Revised from Python on Dec 25, 2026. | Dec 25, 2026 |
| 7 | The pricing core is written once in C++ and called from R through Rcpp, packaged as an R package. | Backtest and live trading must run identical pricing code. | Dec 25, 2026 |
| 8 | Short model lookback, long backtest. | How much history the model reads is a separate question from how many events are needed to judge it. | Dec 25, 2026 |
| 9 | Dashboard is built last. | Not needed until the system trades. | Dec 25, 2026 |
| 10 | Experiment E1 runs in Phase 0, before any order logic is written. Its result decides whether near-the-money speed trading and low-latency infrastructure are pursued. | E1 needs only the recorder and timestamps, and a negative result removes a whole strategy and its infrastructure cost early. | Dec 25, 2026 |
| 11 | Layer 1 uses a single discrete, window-weighted variance formula with time-varying per-second variance and a tracking-error term (Section 6.2). | Exact for discrete prints; one code path in the pricing core; carries seasonality, scheduled releases, and the volume clock. | Dec 25, 2026 |
| 12 | Layer 1 is fitted and scored on historical BTC data and `expiration_value` (evaluation track A), starting in Phase 0. | Needs no order books; far larger sample than recorded quotes. | Dec 25, 2026 |
| 13 | The tail parameter is fitted on standardized settlement outcomes by time-to-settlement bucket. | Tail heaviness depends on horizon. | Dec 25, 2026 |
| 14 | Blend coefficients are fitted walk-forward, never hand-set; the model coefficient is the primary edge test. | Forecast encompassing; prevents manufactured disagreement. | Dec 25, 2026 |
| 15 | ML corrections act on distribution parameters, not individual strikes. | Preserves monotonicity; avoids pseudo-replication. | Dec 25, 2026 |
| 16 | Distributional scores (PIT, log score, CRPS) are added alongside strike-level scores, at fixed checkpoints. All model-versus-market scores are reported by edge-map bucket and time to settlement, never only pooled. | Matches the model's output; a model can win in one bucket and lose in another, which pooled scores hide. | Dec 25, 2026 |
| 17 | All recorded data carries exchange and local receive timestamps from one disciplined clock; backtests use receive time plus latency. | Spot leads the book, so misaligned timestamps create fake edge. | Dec 25, 2026 |
| 18 | A minimal pricing core (v0) and the market-fit function are built in Phase 0. | E1 needs fair-value changes for every strike and the market-implied width. | Dec 25, 2026 |
| 19 | E1's fair value is the market's own fitted distribution, re-centered by the move. Edge-map buckets use z computed with the market-implied width. | Isolates speed from width disagreement; bucket membership does not depend on the model being tested. | Dec 25, 2026 |
| 20 | E5 is implemented as a variance-model variant inside the unified formula and tested on track A from Phase 0, including a nested HAR test with forecast volume. | Avoids a second pricing formula; needs only BTC history, so it need not wait for Kalshi data. | Dec 25, 2026 |
| 21 | The live engine logs a model tape: center, width, and every strike's probability at each decision point. | E2 markouts are measured against model fair value, and live results are compared with what the engine believed at the time. | Dec 25, 2026 |
| 22 | Check the recorded book against periodic REST snapshots, allowing for timing differences, and log mismatches. (P1; its timestamp and clock-sync part is Decision 17.) | Sequence checks alone may miss a book-building error. | Dec 25, 2026 |
| 23 | Recording starts immediately. If the C++ recorder is not running promptly, the R snapshot stopgap runs until it is. (P2) | Unrecorded depth can't be recovered. REST snapshots are too coarse for E1, so the stopgap does not replace the recorder. | Dec 25, 2026 |
| 24 | Halt on crossed quotes across strikes; only flag mid inversions. (P3) | Wide spreads alone can invert mids. | Dec 25, 2026 |
| 25 | Blend weights are non-negative and, in the baseline, shared across strikes; wide-spread quotes are downweighted. Variants that vary by strike or price must pass a monotonicity check. (P4) | Limits overfitting and noisy inputs. Non-negative weights guarantee a monotone ladder only when a, b, and c are the same for every strike. | Dec 25, 2026 |
| 26 | Solve Kelly jointly over the settlement grid, including existing positions. (P5) | Strikes in one event are one bet. | Dec 25, 2026 |
| 27 | Demo tests order handling; a paper ledger on production data judges performance. Both run in Phase 3. (P6) | Demo fills and prices may not reflect production. | Dec 25, 2026 |
| 28 | Correct the bias of the index source as well as adding its error variance, and open no trades in the final minute until that error is measured. (P7; its release-calendar and tail-by-horizon parts are in Sections 6.4 and 6.6.) | The error dominates near settlement, and a bias shifts every strike the same way. | Dec 25, 2026 |
| 29 | Simulate order latency, keep a final holdout, log every model variant tried, and decompose each trade's profit. (P8; fixed scoring times are in Section 7.) | Protects against a lucky or unrealistic backtest. | Dec 25, 2026 |
| 30 | Phase 1 has a pass/fail gate: the blend must beat the market out of sample. (P9) | "Compared with" allows a model that loses to move forward. | Dec 25, 2026 |
| 31 | Every resting order carries an expiry, and post-fill fair value is measured before relying on maker orders. (P10) | Protects against a dead process and adverse selection. | Dec 25, 2026 |
| 32 | The system runs continuously and unattended. The laptop is for research only; nothing that must keep running depends on it. | Kalshi's hourly events run around the clock, and unrecorded depth can't be recovered. | Dec 25, 2026 |
| 33 | The recorder and the live engine are separate programs that restart independently. | A crash or update in one must not stop the other. | Dec 25, 2026 |
| 34 | Health alerts go through an outside service that expects regular check-ins (a dead man's switch). | A server can't report its own failure. | Dec 25, 2026 |
| 35 | Recordings are archived to cloud storage every hour. A local copy is deleted after 7 days, and only once the archived copy is confirmed identical. | The disk fills in about a month otherwise, and recordings can't be replaced. | Dec 25, 2026 |
| 36 | The recorder stores compressed raw messages; a separate R step converts them to Parquet. Revises the storage detail in Decision 6. | Lighter on a small server, and Parquet can be rebuilt if the conversion changes. | Dec 25, 2026 |
| 37 | When trading unattended, the engine fails safe: short order expiry, automatic halts, reconciliation with Kalshi at every start, and human approval to resume after a serious halt. | Nobody is watching when something goes wrong. | Dec 25, 2026 |
| 38 | Models are refitted on a schedule. New parameters are used only if they pass fixed checks; otherwise the last good set stays in use. | An unattended bad fit would otherwise go straight into trading. | Dec 25, 2026 |
| 39 | Size each position from one probability and its cost: p = market mid + w · (model − market mid), then quarter Kelly, then hard limits. No separate weights for time, strength, or horizon. (Section 8) | Those factors overlap, so weighting each would double-count. | Dec 25, 2026 |
| 40 | Start with a single fitted w and paper trade until it is fitted. Versions by time or strike distance are added only if they improve results on unseen events. | Trust in the model changes stakes more than anything else, and extra versions invite overfitting. | Dec 25, 2026 |
| 41 | The purpose is to build a model that predicts where BTC will be at a given time, as a probability distribution, and decides whether to buy each contract. The model decides; no views are entered by hand. Other mispricings are a bonus. Revises the original goal. (Sections 1, 2, 6.3) | Set by the project owner. | Dec 26, 2026 |
| 42 | Near-the-money strikes are allowed for trades based on a prediction. Revises Decision 4, which allowed them only if E1 found a delay. | A view on direction matters most near the money; E1 tests only speed. | Dec 26, 2026 |
| 43 | A contract is bought only when the model's probability exceeds its full cost. Real money waits until the model's paper trades are positive after fees on unseen events. | Being right more than half the time still loses money if the price is too high. | Dec 26, 2026 |
| 44 | Improving the prediction is the priority: direction signals (E7) from order-book and trade data, then width and shape. Experiments on other mispricings continue where they are cheap, but nothing waits for them. | The prediction is the product. | Dec 26, 2026 |
| 45 | Until a direction signal passes E7, the prediction is centered on BTC's current price. | None of the first 11 inputs tested predicted direction reliably. | Dec 26, 2026 |

## 5. System architecture

```
  Kalshi WebSocket/REST ─────┐
  (books, trades, lifecycle, ├──► Recorder ──► Parquet store ──► Research (R)
   relayed BRTI)             │   (all events,   (partitioned     vol models, calibration,
  Constituent exchange ──────┘    all strikes,   by date)        market fit, backtester,
  order books and trades          receive                        ML layer, experiments
                                  timestamps)                         │
                                                                      │ fitted parameters
                                                                      ▼
                                       Pricing core (shared C++ library):
                                       Layer 1 formula, market fit, z buckets
                                                                      │
                                                                      ▼
                              Live engine (C++)
                              ├─ market state and local order books
                              ├─ nowcast of the index
                              ├─ pricing: P(settle > K) for every strike
                              ├─ strategy: edge vs. fees, take vs. rest, sizing
                              ├─ risk checks, automatic halts, kill switch
                              └─ execution: Kalshi order client
                                          │
                                          ▼
                              Logs, alerts, P&L records, model tape (dashboard later)
```

**Recorder requirements.** Every message keeps the exchange timestamp and the local receive timestamp from a synced clock (Decision 17). The local book is periodically compared with a REST snapshot, allowing for timing differences, and mismatches are logged (Decision 22).

### Continuous operation

The system is designed to run for months without supervision (Decision 32). Running continuously does not mean trading continuously: the engine trades only when it finds an edge.

| Need | Approach | Status |
|---|---|---|
| Survive crashes and reboots | Each program is a system service that restarts itself | Recorder: running |
| Notice failures | Check every 2 minutes that the recorder is up, every feed is fresh, the clock is synced, and disk space is left; report to an outside dead man's switch | Built |
| Never fill the disk | Hourly archive to cloud storage, then verified deletion after 7 days | Built |
| Process data daily | Scheduled conversion to Parquet and a daily summary of gaps, disconnects, and volumes | To build |
| Keep models current | Scheduled refit with checks before use (Decision 38) | To build |
| Handle Kalshi downtime | Expect the Thursday 03:00–05:00 ET maintenance pause: no alerts, no open orders going in, full resync after | Alerts: built |
| Update safely | Deploys restart one program at a time and avoid the minutes around each settlement | To build |

## 6. Model specification (v2)

The model has three layers. Layer 1 turns BTC data into a full distribution for the settlement average. Layer 2 compares that distribution with the one implied by the Kalshi ladder and blends the two. Layer 3 turns probabilities into orders. An optional ML layer corrects Layer 1's parameters and is kept only if it beats Layer 1 out of sample.

Layer 1 is built from three parts that are fitted and tested separately. The **center** is the best current estimate of the index. The **width** is the forecast variance over the remaining time, weighted by the averaging window. The **shape** is the standardized distribution that converts a z-score into a probability. Each part fails in a different way, has its own diagnostic, and maps onto one row of the edge map (Section 2): near-the-money strikes depend on the center (E1), middle strikes on the width (E5, E6), far strikes on the shape (E4), and the final 60 seconds on the in-window part of the formula (E3).

### 6.1 Notation

T is the settlement time and t is now, both in whole seconds, with τ = T − t. The settlement average A is the mean of the w = 60 index prints at seconds T−59, …, T (convention in Section 3.2).

S is the current nowcast of the index (Section 6.3). σ²_s is the forecast variance of the one-second log change ending at second s. n_s = min(60, T − s + 1) is the number of window prints at or after second s. Σ_obs is the sum of window prints already observed, and n_rem is the number not yet observed. e² is the relative variance of the system's tracking error against the true index (Section 6.5).

For strike K, `z_K = (E[A] − K) / sd(A)`. When z is used to assign edge-map buckets, sd(A) comes from the market-implied scale σ_m (Section 6.8), so buckets stay fixed as the model changes.

### 6.2 Layer 1: one pricing formula for the whole event

```
E[A]    = (Σ_obs + n_rem · S) / 60
Var(A)  ≈ S² · [ Σ_{s = t+1 .. T}  σ²_s · (n_s / 60)²  +  e² ]
P(YES)  = F_τ( (E[A] − K) / sd(A) )
```

F_τ is the unit-variance shape distribution for the current time-to-settlement bucket (Section 6.6). The standard normal CDF is the baseline.

This formula covers both regimes with one code path. Before the window opens, every remaining second has n_s = 60 and counts fully. Inside the window, the weights fall as prints lock in. With constant σ it reproduces the v0 results (τ_eff ≈ τ − 40 seconds before the window, and S²σ²τ³/(3w²) inside it), but it is exact for discrete prints. The difference matters at the end: five seconds out, the continuous formula understates variance by about a quarter.

**Final 60 seconds (E3).** Inside the window, Σ_obs comes from the relayed running average (Section 3.2) or from recorded prints. With 15 seconds left and volatility near 50% annualized, the market part of sd(A) is only about $2–3, so a few dollars of tracking error can dominate the answer. E3 tests this in shadow mode before any live use, and no new trades are opened in the final minute until tracking error is measured (Decision 28).

Because σ²_s may vary second by second, intraday seasonality, scheduled releases, and the volume clock all enter through the same sum (Section 6.4). The formula works in price space and treats the index as a martingale, which matches the index's design, so the −σ²/2 lognormal term is not needed. The baseline has zero drift apart from the short-horizon lead-lag term in Section 6.3. Predictions of direction are added in "Directional view" there. For the daily 5pm ladder (Phase 5), revisit whether a log-space version is more accurate.

In the pricing core, the pre-window part of the sum is computed in one-minute buckets, with σ² per second constant within each minute. The window itself is summed second by second.

### 6.3 Center: nowcasting the index

S should be the best estimate of the index right now, not its last received value. Candidate sources, in increasing order of effort, are the latest relayed index value (Section 3.2), the same value adjusted for measured relay delay, and an in-house reconstruction from constituent order books using the published methodology. How far each one lags the true index is measured as part of E1, which uses the same data, timestamps, and code.

The index is computed from order books with no look-back window, so its own past should carry essentially no information about its next move. Short-horizon predictability, if any, comes from other venues that reprice first. Fit a lead-lag regression of the index's change over the next k seconds (k from 1 to 30) on recent returns of faster venues, and use its prediction as expected drift over that span only. Beyond about 30 seconds, drift is zero; published results found 2–24 hour trend features unhelpful.

Candidate leading venues must be ones the project can legally access. Coinbase (a constituent) and CME bitcoin futures (trading 24/7 since May 29, 2026, apart from a weekly two-hour maintenance window; paid data) are the first candidates. Offshore venues that block US access, such as Binance's global endpoints, are excluded; geographic restrictions are never routed around.

**Direction (Decision 41).** A direction signal shifts the center away from the current price: center = S · (1 + shift · width), with the shift predicted from data and capped at half a width. Only signals that pass E7 are used. None has yet, so the shift is zero and the model assumes BTC is equally likely to rise or fall (Decision 45). It still makes real predictions, because the chance of ending above each strike depends on distance, time left, and volatility.

The working version is in `research/model/`: `fit.R` fits it, and `predict.R` predicts the next hour and decides.

**Nowcast priority depends on E1.** On an E1 go, the center is the critical component: invest in the in-house reconstruction and the lead-lag model, and score near-the-money strikes separately. On a no-go, the center only needs to be accurate enough to place strikes in the right z bucket, and effort moves to width and shape.

### 6.4 Width: the volatility forecaster

The target is the window-weighted integrated variance over whatever time remains, from 60 minutes down to seconds. On the ordinary (calendar) clock, per-second variance is modeled as

```
σ²_s = L_t · φ(minute-of-week of s) · J(s)
```

where L_t is the deseasonalized volatility level forecast at time t, φ is a seasonal factor normalized to average 1 (fitted walk-forward, never on test data), and J(s) is an event multiplier that equals 1 except around scheduled releases.

**Level.** A HAR regression in logs forecasts deseasonalized realized variance over the next h minutes from deseasonalized realized variance over the last 5 minutes, 15 minutes, hour, day, and week. Fit separate regressions for h = 60, 30, 15, and 5 minutes and interpolate between them. The short components matter because minute-scale volatility clusters within the hour. Convert log forecasts back to variance with a bias correction (exp(ŷ + s²/2) or a smearing estimate), since exp(E[log RV]) understates E[RV]. The v0 EWMA forecaster stays as the first benchmark.

**Scheduled releases.** Maintain a calendar of high-impact releases, such as CPI and payrolls at 8:30 ET and FOMC decisions at 2:00 ET. At each release second, add a jump variance estimated from BTC's historical moves around past releases of the same type, and optionally raise J for the following minutes. The market knows the calendar too, so this mainly prevents large errors rather than creating edge.

**Volume clock (E5).** The volume clock replaces the calendar model of σ²_s with

```
σ²_s = κ_t · V̂_s
```

where V̂_s is forecast trading volume on constituent exchanges in second s and κ_t is variance per unit of volume. Realized volume is known only up to now, so V̂ needs its own forecast (a HAR regression on log volume with time-of-day factors). Use constituent-exchange volume only, since volume on other venues can be inflated. Two tests, both on track A: a nested test that adds forecast log volume as a regressor in the calendar-clock HAR (if its coefficient improves QLIKE and settlement log score, volume carries information beyond time-of-day seasonality), and the full volume clock against the calendar clock with time-of-day factors. Kept only if it wins out of sample.

**Candidate additions.** Each is kept only if it improves QLIKE and settlement log score out of sample. Realized semivariances (downside moves typically predict volatility better than upside ones). A jump component from bipower variation. Short-dated options implied volatility as an extra regressor: CF found implied volatility alone did worse than realized volatility, but it may still add information alongside realized measures, especially around releases (open question 5).

**Index-scale check.** Because the index is built from consolidated order books, its one-second changes may not behave like a random walk at the shortest scales. Compare variance per second measured from 1-second, 5-second, and 1-minute returns (a variance-ratio check). If they differ, the in-window part of the sum uses the empirically measured short-scale variance rather than the minute-scale forecast divided by 60.

The v0 global volatility scale factor is dropped. Its role is taken over by the shape calibration, which can vary with τ.

Tooling: HAR is ordinary least squares (`lm` or `fixest`); realized measures and bipower variation are in `highfrequency`.

### 6.5 Tracking-error term

e² captures the gap between the index the system sees and the true index. Measure it directly: for every settled event, compute the settlement average from the data the system had in real time and compare it with `expiration_value`. e² is the variance of the relative difference, estimated separately for each candidate source (relayed index, direct feed, in-house reconstruction). The mean of that difference is the source's bias: correct S for it before pricing, so that e² covers only the remaining noise. Near settlement, the market part of Var(A) shrinks toward zero while e² does not, so e² dominates the last 20–30 seconds. The size of e² for each source is the main quantitative input to open question 1.

e² may also vary with conditions. When constituent exchanges disagree, the nowcast is less certain. Letting e² rise with cross-exchange dispersion is the Layer 1 alternative to using exchange disagreement as a blend input in E6; both are tested.

### 6.6 Shape

For each historical event and each checkpoint, compute the standardized outcome z = (A − E[A]) / sd(A) using the model as it would have run at that moment. Fit the shape F_τ separately by τ bucket. The default is a Student-t rescaled to unit variance, with tail parameter ν(τ). Expect heavier tails at short horizons, where fewer one-second returns are aggregated and the volatility forecast is less certain.

Test for skew, for example with a skewed-t. The CF finding that upside strikes settle YES less often than priced is a specific claim about skew, and this test checks whether realized outcomes support the market's pricing or the model's.

### 6.7 Calibration data for Layer 1

Layer 1 needs only BTC prices and settlement values, not Kalshi quotes. Settled KXBTCD events report `expiration_value`, and exchange trade and order-book history goes back years. A synthetic settlement can therefore be built for every past hour from constituent-exchange data and checked against real settlements wherever they exist. Layer 1's width and shape, and E5, are fitted and scored on this history (evaluation track A, Section 7), starting in Phase 0. Kalshi quotes are needed only from Layer 2 onward.

### 6.8 Layer 2: market-implied distribution and blend

**Market fit.** For each ladder snapshot, fit the same parametric family as Layer 1 (center μ_m, scale σ_m, and a tail or skew parameter) to the ladder, treating each strike's YES bid and ask as an interval. The loss is zero when the fitted P(settle > K) lies inside the interval and grows with distance outside it, weighted by inverse spread. Do not difference raw mids: differencing amplifies noise and is worst in the wide-spread tails. The fit yields a market center and a Kalshi-implied volatility in the same units as Layer 1.

The market fit is a pricing-core function with several users: the Layer 2 blend, E1's fair value (Section 9), E4's outlier detection (residuals from the fitted curve), E6's inputs, and edge-map bucket assignment (Section 6.1). It is built in Phase 0.

Two diagnostics come directly from this fit. Kalshi-implied versus forecast volatility by time of day exposes seasonality misspecification on either side. Market center versus the nowcast S is a staleness signal.

**Fixed blend.**

```
logit(p) = a · logit(p_model) + b · logit(p_market) + c
```

p_market comes from the fitted market curve. In the baseline, a and b are non-negative and a, b, and c are shared across all strikes, which keeps the blended ladder monotone. They are fitted walk-forward on log loss, with wide-spread quotes downweighted.

**Price-bias variant.** A second version adds a price-dependent term to c so the blend can learn longshot-type biases; test whether CF's daily-contract finding holds for hourly events. A step between price buckets can make the ladder non-monotone, so use a smooth term and check every blended ladder. If a ladder fails, project it back to a monotone one (isotonic regression) before use, and count how often that happens.

**Varying blend (E6).** A third version lets a, b, and c depend on a few inputs: time left, strike distance z, disagreement between constituent exchanges, and one-sided order flow on Kalshi. Start with simple forms, such as separate weights per time-left bucket or a few interaction terms, not a flexible model. Staleness after a fast spot move is where the model's weight is most likely to rise. Weights that depend on z need the same monotonicity check as the price-bias variant. Kept only if walk-forward log loss beats the fixed blend.

**The blend is the edge test.** A walk-forward estimate of a that is significantly above zero, with event-clustered standard errors, means the model carries information the market does not. If a is near zero, there is no edge, however large the model-market disagreements look. With varying weights, the test is whether a is above zero in some bucket fixed in advance, which makes the held-out weeks (Section 9) essential. Blend weights are fitted, never hand-set: lowering b to make room for trades would create trades that the data says lose money.

**Data.** Until recorded books cover enough events, fit on 1-minute candles, using their YES bid and ask fields rather than last-trade prices, which go stale on illiquid strikes. Refit on recorded books once they are available, and compare the two fits.

### 6.9 ML layer

ML corrections act on distribution parameters (log-width, and possibly center), not on individual strikes. Per-strike classifiers are excluded for two reasons: rows within an event are near-duplicates, which inflates the apparent sample size, and independent per-strike corrections can produce non-monotone ladders.

The first experiment is LightGBM predicting deseasonalized log realized variance over the remaining interval, with the HAR forecast passed as `init_score` so the trees learn only a correction. Candidate features are order-flow imbalance on leading venues, funding rates, time of day, options-implied volatility, and recent jump activity. Score with QLIKE first, then with settlement log score through the Layer 1 formula. If covariate-dependent shape is needed later, use distributional regression (`gamlss`) fitted on the log score of the realized settlement.

Every ML component uses nested walk-forward for hyperparameters and is kept only if it beats Layer 1 out of sample (Decision 2).

### 6.10 Layer 3: decision rules

For each strike, compute the edge for YES and NO at executable prices, with every edge stated net of fees. Then choose between taking now and resting an order:

`value_take = edge at the current ask, after the taker fee`

`value_rest = P(fill) × (edge_if_filled + average move after fills)`

The average move after fills is usually negative, because resting orders tend to fill when the price is moving against them (adverse selection). Resting orders pay no fee on KXBTCD. An unfilled resting order is not worth zero, since the bot can still take later if the edge remains, so `value_rest` slightly understates resting.

Example: taking is worth 1.25¢. A resting bid has 5¢ of edge if filled and a 40% chance to fill. If the average move after fills is −3¢, resting is worth 0.4 × 2¢ = 0.8¢, so take. If it is −1¢, resting is worth 0.4 × 4¢ = 1.6¢, so rest.

P(fill) and the post-fill move come from E2. The post-fill move is measured against the model's fair value as well as the mid, using the model tape (Decision 21). Both must be measured before the bot relies on resting orders, since a zero maker fee doesn't help if fills mostly happen when the quote is wrong (Decision 31). Trade when the better of the two values exceeds a buffer. Size as described in Section 8, "Position sizing".

### 6.11 Data sanity checks (all layers)

On a "greater" ladder, P(YES) must not increase as strikes rise. Halt when a higher strike's best YES bid exceeds a lower strike's best YES ask: treat it as stale quotes or a crossed book, not an opportunity. If only the mids are inverted, flag it and continue, since wide spreads alone can cause that (Decision 24). Also halt on stale BTC data, WebSocket sequence gaps, or unexplained large model-versus-market disagreement. Halt as well when the relayed index or the nowcast is older than a set threshold, or when the two disagree by more than a set multiple of the measured tracking error.

### 6.12 Model build order

| Phase | Model work | Serves |
|---|---|---|
| 0 | Pricing core v0 (Section 6.2 formula, normal shape, EWMA volatility) with its R wrapper; market-fit function; nowcast candidates and tracking error per source; track A historical dataset; E5 on track A | E1, open question 1, Decisions 18–20 |
| 1 | Width forecasts in order: EWMA, HAR with seasonality, release calendar, E5 variant. Tail shape by horizon and skew test. Fixed blend and its edge test (candles first, then recorded books). E3 in shadow mode. E6 as a blend variant. | Phase 1 exit gate |
| 2 | E4 from market-fit residuals; ML layer; model-tape data and post-fill markouts for E2 | Phase 2 exit gate |

After E1, priorities shift as described in Section 6.3: a go makes the center the critical component; a no-go moves effort to width and shape, which drive the middle and far strikes.

## 7. Evaluation and backtesting principles

**The event is the unit of independence.** All strikes in an event settle on the same number, so they count as roughly one observation. Use standard errors clustered by event.

**Two evaluation tracks.** Track A scores Layer 1 against realized settlements over BTC history: every past hour, built from constituent-exchange or recorded index data, with the real `expiration_value` wherever it exists. It has a large sample and is used to fit and check width, shape, and E5. Track B scores the model against the market on Kalshi quotes, first from candles and then from recorded books. It is smaller, and it is the only track that can establish edge.

**Checkpoints.** Score at fixed times to settlement: 60, 30, 15, 5, and 1 minute, plus 45, 30, 15, and 5 seconds inside the window (the E3 checkpoints). Each event contributes one score per checkpoint. Report results per checkpoint, never pooled across all ticks.

**Reporting by bucket.** Every model-versus-market score is reported by edge-map bucket (Section 2, using market-implied z) crossed with time to settlement. A model can beat the market on middle strikes while losing near the money, and a pooled score would hide both. Each experiment's verdict is read from its own bucket. Buckets and thresholds are fixed before looking at results, and the most recent weeks are held out for a final check (Section 9).

**Distributional scores (Layer 1).** Probability integral transform (PIT) histograms by τ bucket: F_model(A_actual) should be uniform. A U-shape means the distribution is too narrow, a hump means it is too wide, and a tilt means the center is biased. The log score of the predictive density at the realized settlement, and CRPS (both in `scoringRules`), give one number per event per checkpoint.

**Strike-level scores (model versus market).** Log loss and Brier score, compared with the market at the same moments. Calibration plots by probability bucket and by checkpoint.

**Variance forecasts.** Score with QLIKE against realized variance over the same remaining interval.

**Statistical tests.** Compare models through per-event loss differences with event-clustered standard errors (a Diebold–Mariano-style test). The blend regression in Section 6.8 is the encompassing test for edge.

**Sample size.** A binary payoff near 50¢ has a standard deviation of about 50¢, so with 2,500 independent events a true 2¢ edge has only about a 50% chance of clearing two standard errors. For about an 80% chance, plan on roughly 4,900 events. That is about 7 months if every hourly event produces a trade, longer if many don't, or more than a decade of daily events. Historical candles and trades can extend the backtest back in time at lower fidelity; recorded depth covers the recent period at full fidelity. This bar applies to establishing trading P&L. Layer 1's width and shape can be estimated far more precisely on track A, and paired model-versus-market loss differences may reach significance sooner than P&L, still with event clustering.

**Walk-forward only.** Fit on the past, test on the next block, roll forward. No parameter, including volatility seasonality estimates, may be fitted on data from the test period. Use the timestamp at which data was known, not when it settled. Leave a gap between each training block and the following test block at least as long as the longest feature or label window, so nothing leaks across the boundary.

**Timestamps and latency.** Every recorded message carries both the exchange timestamp and a local receive timestamp from one disciplined clock. The backtest may use only data received before the decision time, plus a realistic order latency. Because spot leads the book, even a few hundred milliseconds of misalignment between spot and book data manufactures fake edge. Measure the delay of each feed (relayed index, in-house reconstruction, Kalshi book) rather than assuming it.

**Realistic fills.** Taker fills happen at the recorded ask, limited by recorded depth. Resting orders fill only when recorded trades show the price was traded through. Charge the fee in force on each date.

**Regimes.** The test period must include quiet stretches, sharp selloffs, weekends, and holidays. Report results per regime, not only in aggregate. Hours containing scheduled releases are reported as their own regime.

**Independence of the judge.** The backtesting chat owns the evaluation harness, separate from the model chat, so the code grading a model isn't tuned alongside it.

**Holdout and variant log.** Keep a final holdout period untouched until the end. Log every model variant tried, since testing many makes a lucky result likely (Decision 29).

**Trade decomposition.** For each YES trade held to settlement (settlement = 1 or 0), split profit per contract into `(settlement − p) + (p − mid) + (mid − fill) − fee`: forecast error and luck, claimed edge, execution, and fee. Mirror this for NO.

## 8. Risk management principles

**Correlation across the ladder.** Positions on different strikes of the same event are one bet on one number. Measure risk as the P&L across a grid of possible settlement values, not per contract.

**Sizing and limits:** see "Position sizing" below.

**Automatic halts:** stale BTC feed beyond a set number of seconds, Kalshi WebSocket disconnect or sequence gap, crossed quotes across strikes (Section 6.11), model-versus-market disagreement beyond a threshold, or repeated order rejections.

**Kill switch:** cancel all resting orders, block new orders, and send an alert. It must be triggerable manually and automatically.

**Order expiry:** set an expiration time on every resting order (confirm the current API field), so orders lapse even if the process or connection dies and the kill switch can't run (Decision 31).

### Position sizing

Size comes from one probability and its cost, and hard limits are applied afterwards (Decision 39). Time, edge strength, and horizon do not get separate weights: they overlap, so weighting each would count the same thing twice.

**1. Decide how much to trust the model.**

```
p = market mid + w · (model − market mid)
```

w runs from 0 (trust the market) to 1 (trust the model). It is fitted walk-forward on past data, never hand-set (Decision 14). Start with a single w. The logit blend in Section 6.8 is the more flexible version of the same idea. Use one or the other to produce p, never both, and move to the logit blend only if it does better on unseen events. Section 6.8 remains the formal test for edge.

**2. Size by edge.**

```
stake = bankroll · ¼ · (p − c) / (1 − c)
```

c is the price plus the fee, per contract. This is quarter Kelly: a bigger edge gets a bigger stake. For NO, use 1 − p and the cost of buying NO. For a resting order the fee is zero, but p must first be adjusted for the average move after fills (Section 6.10). Skip any trade whose edge, p − c, is below the safety buffer.

Example: a $10,000 bankroll, mid 50¢, ask 52¢, and a model probability of 60%, so c is about 53.7¢.

| Trust (w) | p used | Edge | Stake from the formula | Contracts |
|---|---|---|---|---|
| 1.0 | 60% | 6.25¢ | about $338 | 628 |
| 0.5 | 55% | 1.25¢ | about $68 | 125 |
| 0.25 | 52.5% | negative | $0 | 0 |

With the 2% event limit below, the first stake would be cut to $200, or 372 contracts. Trust changes the stake far more than the formula does, so fitting w deserves more work than refining the formula.

**Where time fits.**

- *Time to settlement* already changes the model's probability. Also test whether w should differ early, middle, and late in the hour (part of E6). Later is not assumed to be better, since near the strike a small price error can flip the result.
- *Time money is locked up* matters little for hourly contracts. For daily ones, compare expected growth per hour when capital is tight.
- *Changes during the hour:* recalculate the target position, and trade the difference only if it is worth more than the extra fees and spread.

**Across strikes.** Strikes in one event are largely the same bet on BTC, so they are not sized separately. Choose all positions in an event together, including existing ones, to maximize expected log wealth across the possible settlement ranges, using the same p values (Decision 26). Those p values must not increase with strike; if they do, repair the ladder first (Section 6.8). The formula in step 2 is the one-strike case of this.

**Limits that override the formula.** These values are placeholders until the bankroll and an acceptable bad-day loss are chosen (open question 4).

| Limit | Placeholder |
|---|---|
| Most that can be lost on one event | 2% of bankroll |
| Most at risk at once, across all events | 5% of bankroll |
| Daily loss that stops trading | 5% of bankroll |
| Largest order | 25% of displayed depth |

Count resting orders as if they will all fill. The daily stop is a serious halt, so a person must approve restarting.

Start with one w, and add versions by time or strike distance only if they improve results on unseen events. Paper trade until w has been fitted.

### Unattended trading

These rules apply before the engine trades without someone watching (Decision 37):

- **Orders lapse on their own.** Every resting order has a short expiry that the engine keeps renewing, so a dead server leaves nothing on the book for long.
- **Reconcile first.** At every start, and daily, compare positions, open orders, and cash with Kalshi. Do not trade until they agree.
- **Two kinds of halt.** Brief problems, such as a stale feed, clear by themselves once data is healthy. Serious ones, such as the daily loss stop, an unexplained balance difference, or repeated crashes, need human approval to resume.
- **Independent stop.** The kill switch works even when the engine is hung, using a separate program.
- **Separate keys.** The recorder keeps its read-only key. Only the engine holds a key that can trade.

## 9. Experiments

Experiments E1–E6 come from the Inspiration chat, combining a market microstructure course (MMM) and a crypto liquidity course (W). E7 was added with Decision 41. E5 has been run; its results are in `research/README.md`. Each one drives a specific decision, and the run order below follows how much data and infrastructure each needs.

| ID | Idea (source lessons) | Phase | Owner chats | Decision it drives |
|---|---|---|---|---|
| E7 | Direction signals (Decision 41) | 0–1, track A | Model | Which predictions of BTC's direction are traded |
| E1 | Kalshi catch-up delay (MMM L3 + W3) | 0 | Data sources, Backtesting, Model (fair value) | Whether to trade near the money and build for speed (Decisions 4, 10) |
| E5 | Volume clock (MMM L7 + W2) | 0–1, track A | Model | Which clock Layer 1 uses |
| E3 | Locked-in settlement average (MMM L4 + W2) | 1, shadow only | Model, Data sources | Whether to trade in the final 60 seconds |
| E6 | Varying trust in the market (MMM L9 + W2) | 1–2 | Model | Fixed or varying blend weights in Layer 2 |
| E2 | Take vs. rest (MMM L7 + W4) | 2–4 | Trading mechanisms, Backtesting | The Layer 3 order-type rule |
| E4 | Ladder shape (MMM L5 + W3) | 2 | Model, Backtesting | Whether to run a relative-value strategy across strikes |

Every experiment follows the evaluation rules in Section 7: walk-forward, event-clustered errors, results reported by edge-map bucket, and buckets and thresholds fixed before looking at results, with the most recent weeks held out for a final check.

### E1 — Kalshi catch-up delay (full spec)

**Question.** After BTC moves, how much of the fair-value change shows up in the Kalshi mid after 1, 5, 10, and 30 seconds? And at our own reaction time, is the remaining mispricing larger than the taker fee plus half the spread?

**Why it matters.** Near the money, the contract price barely depends on volatility, so the only edges there are direction (E7) and speed (Section 2). E1 tests speed. If Kalshi catches up faster than we can react, near-the-money speed trading is dropped before any order logic is written.

For scale, at about 50% annualized volatility and 30 minutes to settlement, a near-the-money contract moves about 0.2¢ per $1 of BTC. Beating the 1.75¢ taker fee plus half the spread then takes roughly an $11 move that Kalshi hasn't priced yet. With 5 minutes left, it takes only about $4.

**Data and recorder requirements.**

| Requirement | Detail |
|---|---|
| Kalshi data | `orderbook_delta`, `ticker`, and `trade` for every open KXBTCD market, with sequence numbers checked |
| BTC data | The relayed index (`cfbenchmarks_value` and `cfbenchmarks_value_5hz`), plus trades and top of book from several constituent exchanges (Section 3.2), not just one |
| Timestamps | Every message stores a local receive timestamp in nanoseconds next to the exchange's own timestamp. All feeds are recorded on one machine, so receive times are directly comparable. |
| Clock sync | The machine's clock is kept synced (for example with chrony), and the measured clock offset is logged |
| Reaction time | Measure the time from receiving a BTC message to Kalshi acknowledging an order. Demo runs in a different AWS region from production (Section 3.4), so demo acknowledgments test mechanics, not production latency. Use round-trip times of harmless read requests to production from the intended host, record the median and 95th percentile, and confirm with real order acknowledgments in Phases 3–4. |
| Model | Pricing core v0 and the market-fit function (Section 6.12, Decision 18) |

**Method.**

1. *Find BTC moves.* Flag times when the nowcast (Section 6.3) moves by at least X dollars within Y seconds, using a grid fixed in advance (for example $5, $10, and $20 within 1 to 5 seconds). Also measure how far each nowcast candidate leads the relayed index; E1 is evaluated with the nowcast the engine would actually use.
2. *Compute the fair-value change.* At each move's receive time t0, take the market's fitted distribution just before the move (Section 6.8) and re-center it by the change in the expected settlement average:

   ```
   ΔE[A]   = (n_rem / 60) · ΔS
   Δfair_K = F( (μ_m + ΔE[A] − K) / σ_m ) − F( (μ_m − K) / σ_m )
   ```

   The n_rem / 60 factor matters inside the final minute, where a spot move shifts only the prints still to come. Using the market's own width isolates the question "has the market re-centered yet?" from "is the market's width right?", which is a separate edge tested elsewhere. With the model's width instead, the ratio at full catch-up near the money would equal σ_model / σ_m, so a market width 20% wider than the model's would show a full catch-up as about 0.83 and look like lag. Also record the Layer 1 Δmodel for comparison.
3. *Measure the catch-up curve.* Record the change in the Kalshi mid at t0 + 1, 5, 10, and 30 seconds (and at sub-second steps if the data allows). The catch-up ratio is Δmid / Δfair.
4. *Test tradability at our reaction time r.* Using recorded asks and depth at t0 + r, would a taker order have had positive edge against the re-centered fair value, after the fee? Count only size actually available at that price.
5. *Check whether the move held.* Compare each hypothetical entry with the mid 30 and 60 seconds later, and with the settlement outcome. Moves that reverse within seconds, such as one exchange glitching, would show up as losses.
6. *Break results down* by time to settlement (0–5, 5–15, 15–30, 30–60 minutes), strike distance z (market-implied), move size and direction, time of day, and book depth.

**Metrics.** The catch-up curve (median and spread of the catch-up ratio at each delay, per bucket); the share of moves that leave a tradable gap at our reaction time; average net cents per hypothetical trade and per day; and the 30-second markout.

**Decision rule.**

| Result | Action |
|---|---|
| **Go:** in at least one bucket, hypothetical taker trades at our 95th-percentile reaction time earn positive average net edge after fees and spread, with an event-clustered confidence interval above zero, often enough to matter | Keep near-the-money strikes in the starting slice; prioritize low-latency hosting and the center component (Section 6.3); run E2 next |
| **No-go:** the gap closes before our reaction time, or net edge is zero or negative | Drop near-the-money speed trading; move the starting slice to middle and far strikes (E4, E5, E6, Section 3.5 bias); deprioritize low-latency hosting; shift model effort to width and shape |
| **Unclear** | Report how much faster we would need to be to turn positive, and rerun with more data or after a hosting change |

The result goes into the Decision Log.

**Pitfalls.** The Kalshi mid can change because makers move quotes, not only because trades happen, and with wide spreads the mid is noisy; a depth-weighted mid may be better. The nowcast may itself lead or lag the index; measure it against the relayed index. Using the model's width instead of the market's biases the catch-up ratio (step 2). Big moves cluster in volatile periods, so results must be reported per regime. Displayed asks can be tiny. Testing many buckets invites false positives, so buckets are fixed in advance and the last weeks are held out.

**Duration.** At least 2 weeks of recorded data, within Phase 0.

### E2 — Take vs. rest

Tests the Layer 3 rule (`value_rest = P(fill) × (edge_if_filled + average move after fills)` against `value_take`). P(fill) and the post-fill move are first estimated from recorded trades in the backtest, by asking how often the price traded through a given resting level and what happened next. Markouts are measured against the model tape's fair value as well as the mid (Decision 21). Our own fills are the real test, so the estimates are confirmed on demo and in small live trading. The rule is kept if predicted values match realized values.

### E3 — Locked-in settlement average (shadow only)

Example: with 15 seconds left, the first 45 seconds averaged $20 above the strike, and BTC drops to $40 below it. If it stays there, the final average is (45 × $20 − 15 × $40) / 60 = $5 above the strike. Traders who price off spot alone would misprice this.

The test compares the in-window formula (Section 6.2) with market prices at 45, 30, 15, and 5 seconds before settlement, without placing orders. The locked-in portion comes from the relayed running average (Section 3.2); verify it against `expiration_value` first. The market part of the model's uncertainty is only about $2–3 with 15 seconds left, so tracking error must be measured and included (Section 6.5).

Because the index is relayed to every authenticated API user, any edge here comes from pricing the locked-in portion correctly and quickly, not from data access; competitors in the final seconds should be assumed to have the same index data. Live use is considered only if measured tracking error is small compared with the gaps found and the shadow edge holds up. Confirm first whether orders are accepted right up to the settlement time (Section 12, question 8).

### E4 — Ladder shape

Uses the Layer 2 market fit (Section 6.8): strikes whose bid-ask interval sits clearly off the fitted curve are candidates. The curve includes a tail or skew parameter, so the market's ordinary smile is not flagged as mispricing. Buy the cheap side and pair it with the opposite side of a neighboring strike, which cancels some BTC exposure. Exclude near-the-money strikes, where implied volatility is unstable, and deep-tail strikes priced at 1–3¢, where the 1¢ tick makes it noisy. Before acting, require real depth behind the quote and a gap that persists, since an outlier can just be a stale quote. Costs include two fees and two spreads. This needs no speed, so it becomes a leading candidate if E1 is a no-go.

### E5 — Volume clock

Specified in Section 6.4. Runs on track A (BTC history and constituent-exchange volume) from Phase 0. Kept only if walk-forward calibration beats the calendar clock with time-of-day factors.

### E6 — Varying trust in the market

Specified in Section 6.8. Exchange disagreement is also tested as a Layer 1 input through the tracking-error term (Section 6.5). Kept only if walk-forward log loss beats the fixed blend.

### E7 — Direction signals

**Question.** Can anything we measure predict whether BTC will be higher or lower at settlement, well enough to pay for the fee and spread?

**Baseline.** "BTC stays where it is."

**Pass rule.** Walk-forward on track A: the settlement log score beats the baseline, with a 95% interval that excludes zero, and the signal still works when the trade starts a minute later. Then, on Kalshi's past prices, trades based on it make money after fees. Both are confirmed on the held-out weeks. Signals that fail are dropped.

**First round: nothing passed.** `research/model/direction.R` tested past returns (5 minutes to 1 day), the balance of volume between rising and falling minutes, distance from the day's high and low, and the Coinbase–Bitstamp gap, on about 24,800 hours from January 2024 to October 2026. The predicted direction was right 49–52% of the time. The Coinbase–Bitstamp gap looked useful 5 minutes ahead, but the effect disappeared a minute later, so it reflected stale prices. Volume balance showed a tiny gain 60 minutes ahead, about what luck gives across 20 tests.

**Next round,** which needs our own recordings: order-book imbalance and order flow on the leading exchanges, large trades, and one-sided flow on Kalshi. Scheduled releases and funding rates can be added from outside data.

## 10. Workstreams and chat map

| Chat | Scope | First deliverables |
|---|---|---|
| Brainstorming | Overall plan and cross-cutting decisions | This document |
| Inspiration | Lessons, papers, reference projects | Reading list: binary option pricing, volatility forecasting (GARCH, HAR), prediction-market microstructure |
| Data sources | Index sources (relayed BRTI, direct license, in-house reconstruction), constituent-exchange data, Kalshi market data, optional options-implied volatility and funding rates | Recorder specification; tracking error for each index source measured against `expiration_value`; relay-delay and nowcast-lead measurements; evaluation of third-party backfill data |
| Model refinement | Layers 1 and 2, pricing core | Pricing core v0 and market-fit function (Phase 0, for E1); track A dataset; volatility forecaster; calibration report against the market by edge-map bucket |
| Backtesting & evaluation *(new)* | Independent scoring and simulation | Walk-forward harness, fill simulator, scorecard |
| Risk & sizing *(new)* | Limits, Kelly sizing, halts | Risk configuration; scenario P&L across the ladder |
| Trading mechanisms | Kalshi execution, order logic, maker vs. taker | Demo-environment order client; order state machine |
| Infrastructure & ops *(new)* | Hosting, monitoring, secrets, deployment | Hosting (default AWS us-east-2), logging and alerting, API key management |
| Dashboard *(last)* | Visualization | — |

## 11. Phases and exit gates

| Phase | Work | Exit gate |
|---|---|---|
| 0. Data collection | Recorder for all KXBTCD events (order books, trades, ticker, lifecycle, both index channels); constituent-exchange feeds; nanosecond receive timestamps, clock sync, and reaction-time measurement (E1 requirements); alerts and archiving; nightly backfill of settled markets including `expiration_value`; pricing core v0 and market-fit function; nowcast candidates; track A dataset and E5; E1 analysis | At least 2 weeks of continuous, gap-checked data with both timestamps; book checks against REST snapshots passing; tracking error measured for each candidate index source; E1 go/no-go recorded in the Decision Log |
| 1. Baseline model | Width forecasts and tail shape (Section 6.12); fixed blend and its edge test; E3 in shadow mode; E6 as a variant | Walk-forward calibration acceptable on tracks A and B, **and** the blend beats the market on out-of-sample log loss in at least one edge-map bucket fixed in advance, with an event-clustered confidence interval on the difference that excludes zero, confirmed on the holdout |
| 2. Backtest | Full simulator with fills, fees, and risk rules; E2 estimates from recorded trades; E4; ML layer | Positive net edge with an event-clustered confidence interval above zero; holds across regimes |
| 3. Paper / demo trading | Live engine run both ways: demo to test order handling, and a paper ledger on production data to judge performance; model tape logged; E2 mechanics checked on demo | At least 4 weeks running unattended; paper-ledger results consistent with the backtest; failure drills passed (killed engine, lost network, and server reboot, each with open orders) |
| 4. Small live | Real money under hard limits | Results within the expected range; no operational incidents |
| 5. Expand | Longer horizons (daily 5pm ladder), more strikes, possibly other assets | Each new slice repeats the gates |

**If Phase 1 fails its gate,** stop and rethink before building the engine. Two weeks of recordings may be too few to pass it, so extend the sample with historical candles (Decision 30).

## 12. Open questions

1. **BTC price source:** Kalshi relays the index (Section 3.2), which may remove the need for a separate license for live trading. The question is which combination of relayed index, direct CF Benchmarks feed, and in-house reconstruction gives the smallest tracking error (Section 6.5) and the earliest nowcast (E1).
2. **Recorder timing (resolved Dec 25, 2026):** the C++ recorder is running, so the R stopgap was not needed.
3. **Hosting:** the recorder runs on Azure in North Central US (Illinois) on student credit, which is enough for recording. The server stops when the credit runs out, so a paid plan must be in place before then. AWS us-east-2, next to Kalshi production (Section 3.4), and Kalshi's lower-latency options (FIX, PrivateLink, VPC peering) matter only if E1 finds a tradable delay.
4. **Capital and risk tolerance:** starting bankroll, and how much could be lost in a bad day and still be acceptable. These replace the placeholder limits in Section 8.
5. **Options-implied volatility:** whether to use Deribit, CME, or IBIT options data as an input.
6. **The final 60 seconds:** the unified formula (Section 6.2) and the relayed running average cover the mechanics. What remains is measured tracking error inside the window and whether the shadow edge holds (E3).
7. **Tax and account checks:** tax treatment of event contracts is not simple; consult a tax professional before scaling.
8. **Trading near settlement:** confirm whether KXBTCD markets accept orders right up to the settlement time, or close earlier (affects E3).
9. **Historical index access:** whether our account has the entitlement for Kalshi's CF Benchmarks REST passthrough, which would give true index history for track A.
10. **Third-party backfill:** whether recorded Kalshi book and index data from third parties can shorten Phase 0. Examples: Kalshi Eye (Kalshi books since October 12, 2026; the relayed index since November 11, 2026) and Mostly Right (one-second hourly-BTC book states since September 8, 2026). Requires checking data quality against our own recordings and each provider's terms, since Kalshi's Developer Agreement restricts redistribution of Kalshi data.
11. **Missing index data:** the liquidity notes say Kalshi's crypto terms resolve strikes NO if data is unavailable at expiration. Confirm which terms govern KXBTCD.
12. **Stale-exchange limit in BRTI:** 30 seconds (model framework) or 10 seconds (liquidity notes). Check the current CF Benchmarks methodology guide before building the reconstruction.
13. **Tradeable events:** what share of hourly events have quotes good enough to trade in the starting slice? This sets how long the evaluation takes.
14. **Settlement window:** Section 3.2 and the Layer 1 formula assume prints from T−59 to T. The first settlement checked (`KXBTCD-26DEC2522`, official value 49,506.96) instead matched T−60 to T−1, to the cent. Confirm on more events with `research/settlement_window.R`, then correct both sections. The pricing core has this as a setting.

## 13. Proposed repository layout

```
kalshi-btc/
  pricing_core/   C++ library: Layer 1 formula, market fit, strike probabilities, z buckets
    rpkg/         R package wrapping pricing_core through Rcpp
  engine/         C++ live engine: feeds, nowcast, order books, strategy, risk, execution, model tape
  recorder/       C++ market data recorder (Kalshi + constituent exchanges) writing Parquet
  research/       R scripts and Quarto notebooks: track A dataset, volatility models, calibration, experiments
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
| Constituent exchanges | The exchanges whose order books BRTI is computed from (Section 3.2) |
| Settlement average | Simple average of 60 one-second BRTI prints before the settlement time |
| Nowcast | The system's best estimate of the index right now (Section 6.3) |
| Tracking error (e²) | The gap between the index the system sees and the true index, measured against `expiration_value` |
| Center / width / shape | The three components of Layer 1: where the distribution sits, how wide it is, and its standardized form |
| Market fit | The parametric distribution fitted to the ladder's bids and asks (Section 6.8) |
| Track A / track B | Evaluation against realized settlements over BTC history / against the market on Kalshi quotes |
| Mid | Midpoint of best bid and best ask |
| Maker / taker | Resting order that waits on the book / order that fills immediately against it |
| Log loss, Brier score | Scores for probability forecasts; lower is better |
| PIT | Probability integral transform: the model's CDF evaluated at the realized outcome, uniform if the model is calibrated |
| CRPS | Continuous ranked probability score, a score for a full predictive distribution |
| HAR | Heterogeneous autoregressive model: volatility forecast from realized volatility over several past horizons |
| QLIKE | A loss function for variance forecasts that is robust to noise in realized variance |
| Encompassing test | A test of whether one forecast adds information beyond another (Section 6.8) |
| Calibration | Whether events forecast at X% happen about X% of the time |
| Fractional Kelly | Bet sizing at a fraction of the growth-optimal Kelly amount, to reduce risk |
| Trust weight (w) | How far the probability used for sizing moves from the market's price toward the model's, from 0 to 1 (Section 8) |
| Walk-forward | Testing that only ever uses past data to predict the next period |
| Near the money / z | How far the strike is from the expected settlement average, in standard deviations of the remaining move: z = (E[A] − K) / sd(A) |
| Implied volatility | The volatility that makes the model's price equal a strike's market price |
| Adverse selection | The tendency of resting orders to fill when the price is moving against them |
| Markout | How the price moved some seconds after a trade, used to judge whether the trade was well timed |
| Model tape | The logged record of the engine's center, width, and strike probabilities at each decision point |
| Catch-up ratio | The share of the fair-value change (from the market's re-centered distribution) that has appeared in the Kalshi mid after a given delay (E1) |

## 15. Sources (checked December 2026)

Kalshi API documentation (docs.kalshi.com): markets, WebSocket quick start, `cfbenchmarks_value` and `cfbenchmarks_value_5hz` channels, CF Benchmarks REST passthrough, candlesticks, historical data. Kalshi fee schedule, effective July 7, 2026, and third-party fee analyses from December 2026 confirming KXBTCD has no maker fee. CF Benchmarks: BRTI index page, WebSocket API documentation, CME CF Constituent Exchanges List v13.7 (August 24, 2026), CME CF Real Time Indices Methodology Guide, and implied weekly Bitcoin report (December 2, 2026). Third-party measurements of Kalshi hosting (November 2026). CME Group announcement of 24/7 cryptocurrency futures and options (June 1, 2026). Tardis.dev documentation for historical exchange data. Settlement-rule summaries for KXBTCD (predictionmarketspicks.com, ticker-tracker.com). Turbine, "Automating strike ladders on Kalshi" (August 2026). kalshibtc open-source project on GitHub. Experiments E1–E6: Inspiration chat, from the market microstructure (MMM) and crypto liquidity (W) courses.

## 16. How the versions were merged

| Topic | Versions said | Kept |
|---|---|---|
| Layer 1 formula | Two formulas, before and inside the window / one discrete formula | One discrete formula (Decision 11) |
| Volatility scale factor | Fit one global factor / drop it | Dropped; shape calibration replaces it (Section 6.4) |
| Market-implied distribution | Difference adjacent mids / fit a curve to bid-ask intervals | Interval fit (Section 6.8) |
| ML corrections | May correct probabilities / act on distribution parameters only | Parameters only (Decision 15) |
| E1 fair value | Layer 1 model change / market's own distribution, re-centered | Market's own, re-centered (Decision 19) |
| E4 method | Smooth curve through implied volatilities / residuals from the market fit | Market-fit residuals (Section 9) |
| E5 timing | Phases 1–2 / Phases 0–1 on track A | Phases 0–1 (Decision 20) |
| Starting slice | Near-the-money strikes / near-the-money only if E1 passes | Depends on E1 (Decision 4) |
| BTC source | License or proxy / Kalshi's relay is a third option | All three compared (open question 1) |
| Sample size for a 2¢ edge | About 2,500 events / about 4,900 | About 4,900, for 80% power (Section 7) |
| Blend terms | Shared across strikes / price-bucket term in c | Shared baseline; price term is a variant with a monotonicity check |
| Ladder halt | Inverted mids / crossed quotes | Crossed quotes (Decision 24) |
| Phase 1 gate | Compare with the market / beat the market | Beat it, read by bucket (Decisions 16, 30) |

Course-derived ideas that are not yet decisions stay in `kalshi_project_notes.md` (market microstructure) and `docs/crypto-liquidity-inspo.md` (crypto liquidity).
