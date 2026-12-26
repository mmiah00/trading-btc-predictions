# Kalshi KXBTCD project notes

These combine the "relevance to your project" notes from Lectures 1–6, 7-1, 8 and 9, grouped by topic. Tags such as (L2 s30) mean Lecture 2, slide 30. Much of the Kalshi application is inference beyond the slides, and nothing here has been tested on Kalshi data. Numerical examples are illustrations only.

## 1. Contract facts to confirm

These come from third-party pages checked in December 2026. Confirm them against Kalshi's own rules and fee schedule.

- A contract resolves YES if the 60-second average of the CF Benchmarks Bitcoin Real-Time Index (BRTI) before the close is strictly above the strike.
- The taker fee is 0.07 × contracts × P × (1 − P), rounded up, with P in dollars.
- Filled resting orders on KXBTCD paid no fee as of December 21, 2026.

## 2. Data recorder (build first)

- Record timestamped book snapshots, every book change and every trade for each strike, with trade direction if available, alongside BTC reference prices (L2 s9–11, L7 s28).
- Record live. One data provider reports that Kalshi's API shows only the current book.
- Use the order-flow identity (added − filled − cancelled = change in depth) to detect missed messages (L7 s28).
- Measure depth and volume by minutes left before settlement (L6 s9–10).

## 3. Probability model

### Baseline

A strike is a digital option, so start with (L1 s18):

    p = Φ( (ln(S/K) − σ²τ/2) / (σ√τ) )

- S is the current reference price, K the strike and σ the volatility in matching time units.
- With more than a minute left, set τ to about the time to close minus 40 seconds, to allow for the 60-second average (Brownian approximation).
- Inside the final minute, condition on the prices already observed.
- Start with zero drift. Add a trend term only if it improves calibration on unseen data (L6 s17–20).

### Volatility

Add each step only if it improves probability calibration on unseen data.

1. Start with simple realized volatility.
2. Adjust for hour of day. Binance BTC volume peaks at about 13:00–16:00 UTC (L2 s30), so test whether volatility does too.
3. Compare Garman-Klass and two-scale estimators (L2 s19–20, L4 s27–32).
4. Remove the hour-of-day effect, fit GARCH to the rest, then add the effect back over the remaining time (L4 s26).

Express every estimate as variance per second before comparing. Mid-based returns can understate volatility, so check BRTI-based estimates against ones from BTC trades (L4 s27). Short-dated BTC options offer a forward-looking comparison (L4 s29).

### Fat tails

Test a jump-diffusion version, especially for far strikes (L7 s10–14). Ignoring small drift terms:

    P(above K) = Σₖ wₖ · Φ( (ln(S/K) + k·μ_J) / √(σ²τ + k·δ²) )

wₖ is the Poisson probability of k jumps, μ_J and δ are the mean and standard deviation of jump size, and σ is the volatility excluding jumps.

### Market information and corrections

- A large gap from the market may mean the market knows something you don't. Test a blend of model probability and market mid (L3).
- On thin strikes, use mids or executable quotes, not last trades (L2 s14).
- Later, try a logistic regression using model probability, market mid, time left, recent BTC moves and book imbalance (L9).

## 4. Deciding what to trade

### Edge

    YES edge = p − YES fill price − fee − buffer
    NO edge  = (1 − p) − NO fill price − fee − buffer

Trade only if the edge is positive. The fill price is the average price for your intended size, walking the book (L5 s9–13), so don't subtract the spread again. Stop adding size when the next contract no longer clears fee and buffer.

Example: p = 0.55 and a 0.52 ask give a fee of about 1.75¢, leaving 1.25¢ before the buffer.

### Across strikes

All strikes in an event settle on one number (L5 s27–28). For K₁ < K₂ with probabilities p₁ and p₂:

    covariance of YES payoffs = p₂(1 − p₁)

With p₁ = 0.6 and p₂ = 0.4, the correlation is about 0.67. Maximize total edge minus a risk penalty on the whole portfolio, and cap risk per event.

## 5. Execution and quoting

### Rest or cross

- Cross when the edge clears costs and is likely to vanish. Otherwise consider resting (L6 s22–23).
- Free resting orders still carry risk, because they tend to fill when your quote is stale (L1 s33).
- When the spread is wider than one tick, test resting inside it (L4 s11).
- Measure how long spreads last and how they change on each strike (L2 s31–32).

### Will a resting order fill? (L7 s22–26)

Solve for n, the expected number of trades:

    n = (queue ahead + your size) / (average trade size) × q × e^(−μΓn)
    q = (e^(μΓ) − 1) / (μΓ)

μ is the cancellation rate and Γ the average time between trades. With 500 contracts including yours, an average trade of 50 and μΓ = 0.1, n is about 5.9 instead of 10. This assumes price-time priority and stable rates, and ignores adverse selection. Trade data alone may estimate μ poorly on thin strikes (L7 s34).

### Adverse selection (L3 s18–19)

With μ now meaning the share of informed flow:

    ask = p(1 + μ) / (1 + μ(2p − 1))
    bid = p(1 − μ) / (1 − μ(2p − 1))

p = 0.55 and μ = 0.10 give about 50¢ bid and 60¢ ask, before fees or margin. Treat μ as a toxicity setting fitted from how fair value moves after your fills.

### Inventory (L8 s16–17)

With q net YES contracts:

    ask = p + 1/k + η(1 − 2q)
    bid = p − 1/k − η(1 + 2q)

k is how fast fill rates fall with distance and η is the inventory penalty. With p = 55¢, 1/k = 3¢, η = 0.1¢ and q = 10, quotes are about 49.9¢ and 56.1¢.

- Across strikes, center strike i at pᵢ − γ(Σq)ᵢ with half-spread 1/k + γΣᵢᵢ/2, where Σ is the payoff covariance and γ your risk aversion.
- Estimate k from recorded fill rates, separately by time to settlement (L8 s13).
- This rule ignores adverse selection, so keep the market blend and toxicity adjustment alongside it.
- Round to valid ticks, and don't cross the book unless you mean to.

## 6. Risk controls

- Give every resting order an expiry. Cancel sooner if BTC moves (L6 s16).
- After a sharp BTC move, pause new orders until data, book and σ are current (L6 s21).
- Expect faster bots, and check for stale data (L1 s53, s69).
- Watch for same-side runs of takers, and pull or widen quotes (L4 s14).
- Don't count on displayed size still being there (L4 s21).
- Near the strike close to expiry, sensitivity φ(d₂)/(Sσ√τ) becomes very large. Widen the buffer or stop quoting (L2).
- Use position limits instead of BTC hedging in the first version (L8).

## 7. Testing and monitoring

- Backtest with only the data available at signal time, realistic delay and real depth. Don't assume a touched price means a fill (L5 s11, L9 s8).
- All strikes and snapshots in one event share one outcome. Split train and test by time and keep events whole (L9).
- Score with Brier score or log loss, then check profit after fees. Win rate misleads for high-priced contracts (L9).
- Compare with simple baselines, especially the market mid.
- Choose settings on one period and test on another (L9 s15–16).
- Log the mid at decision time, fill price and fee for every order, and review the whole slippage distribution (L5 s13–15).
- Split each YES trade's profit per contract (L6 s13), with settlement equal to 1 or 0:

      (settlement − p) + (p − mid) + (mid − fill) − fee

  These are forecast error and luck, claimed edge, execution and fee. Persistent negative forecast error alongside positive claimed edge suggests overconfidence.

## 8. Later or skip

- Hasbrouck-style impact regression with BTC returns included (L3).
- Dynamic programming for crossing, resting or waiting near settlement (L7 s15–19).
- PIN, the Roll model, market impact fitting, VWAP schedules and large-order execution models.
- Competing on sub-second signals (L9 s12).
- LLMs for live probabilities. They're more useful for building and testing.

## Suggested build order

1. Data recorder.
2. Baseline probability with realized volatility.
3. Backtest and calibration scoring against the market mid.
4. Volatility and probability improvements, one at a time.
5. Paper trading with taker orders and strict limits.
6. Resting orders and inventory-aware quoting.