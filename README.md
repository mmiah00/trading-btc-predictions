# Trading BTC Predictions

A model that predicts where Bitcoin will be at a given time, and a system that uses it to trade Kalshi's Bitcoin markets: **how likely is Bitcoin to end above each price, and is the contract worth buying?**

If a market asks whether Bitcoin will be above a certain price at 1pm and the model says it probably won't, the system buys NO. If the model says it probably will, it buys YES. Either way, it buys only when the chance of winning is higher than the cost.

## The market

Every hour, Kalshi lists contracts that ask whether Bitcoin will be above a certain price at the top of the hour. Each contract pays $1 if the answer is yes and nothing if it is no, so a price of 40¢ implies roughly a 40% chance. One event has many contracts at different prices ("strikes"), and together they show how the market sees the full range of outcomes.

Settlement uses the average of a Bitcoin index over the final 60 seconds, not a single price. That makes each contract a small options-pricing problem.

## Goals

1. **Predict where Bitcoin will be.** Produce a full probability distribution for its price at settlement, not just a single guess.
2. **Decide automatically.** Use that distribution to judge every contract and choose whether to buy YES, buy NO, or do nothing.
3. **Trade only when it pays.** Being right isn't enough if the contract costs too much, so the predicted chance must exceed the price, the fee, and a safety margin.
4. **Run continuously and safely.** Operate around the clock with monitoring, strict loss limits, and automatic shutoffs.

## Where an edge could come from

| Source | Idea |
|---|---|
| **Direction (main focus)** | Predict whether Bitcoin will be above or below a price at settlement |
| Volatility | Forecast how much Bitcoin will move better than the market does |
| Speed | React to Bitcoin's moves before Kalshi's prices catch up |
| Pricing biases | Find strikes that are consistently too cheap or too expensive |
| Final minute | Price the part of the settlement average that is already known |
| Execution | Use resting orders, which pay no fee, when they are likely to fill at a good price |

Mispriced contracts are a bonus, taken where possible. Each idea is a separate experiment with its own pass or fail rule. Ideas that fail are dropped.

## How it fits together

1. **Record** live data from Kalshi and seven crypto exchanges.
2. **Predict** the settlement: where Bitcoin will be, how uncertain that is, and how likely extreme moves are.
3. **Compare** the prediction with Kalshi's prices, and trust it only as far as its track record supports.
4. **Decide** what to trade, how much, and whether to take a price or wait for a better one.
5. **Control risk** with position limits, loss limits, and automatic halts.

The live components use C++ for speed. Research uses R and calls the same C++ pricing code, so what is tested is what runs.

## Principles

- **No peeking at the future.** Every test uses only what was known at the time.
- **Rules before results.** Tests and pass marks are set in advance, and recent data is held back for a final check.
- **Realistic costs.** Simulated trades pay real fees at prices that were actually available.
- **Evidence before money.** Real capital follows proof, starting small.

## Repository

| Folder | Contents |
|---|---|
| [`recorder/`](recorder/README.md) | C++ market data recorder, with cloud deployment and monitoring |
| [`pricing_core/`](pricing_core/README.md) | C++ pricing library and its R package |
| [`research/`](research/README.md) | R code for data, forecasts, and experiments |
| [`engine/`](engine/README.md) | C++ order engine: per-second pricing and the model tape, shadow quoting, live quoting (demo exchange, and real money only with a key limited to placing and canceling orders), and the cancel-latency probe |
| [`publisher/`](publisher/README.md) | What the dashboard shows, sent from the server |
| [`dashboard/`](dashboard/README.md) | The public record of the trading system (React + TypeScript) |

*For research and education. Nothing here is financial advice.*
