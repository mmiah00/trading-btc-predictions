# Research

Run everything from the project root. Needs `install.packages(c("arrow", "Rcpp", "bit64", "dplyr", "jsonlite", "testthat"))`, plus the recorder's `libsimdjson-dev` and `libzstd-dev`.

## Get new data into R

```bash
recorder/deploy/pull.sh <server-ip>           # copy finished files from the server
Rscript research/convert/convert.R            # convert new files to data/parquet
```

```r
source("research/load.R"); library(dplyr)
open_data("trade") |> filter(date == "2026-12-26", exchange == "coinbase") |> collect()
```

`date` is the UTC date. Always filter `kalshi_book` by date or ticker before `collect()`: it holds about 60 million rows per day.

## Tables

| Table | One row per |
|---|---|
| `kalshi_book` | Book change, or price level of a snapshot |
| `kalshi_trade`, `kalshi_ticker` | Trade, ticker update |
| `kalshi_index`, `kalshi_index_5hz` | BRTI value, once per second and up to five times per second |
| `kalshi_market` | Market, when first seen in a file or when its status changes (strike, open and close times) |
| `kalshi_lifecycle` | Market opening, closing, or settlement message |
| `trade` | Trade on any of the seven exchanges |
| `quote` | Best bid and ask on any of the seven exchanges |
| `recorder_event` | Connect, disconnect, gap, clock check, and so on |

## Units and conventions

- `recv_ns` is when our server received the message; `exchange_ns` is the exchange's own time. Both are integer nanoseconds, UTC. **Backtests must use `recv_ns`.**
- Kalshi prices ending in `_e4` are 1/10,000 dollar (5700 = $0.57). Sizes ending in `_e2` are 1/100 contract.
- `trade.is_replay` marks trades sent as history when we connected. Their `recv_ns` is not when they happened, so drop them from timing work. LMAX has no `taker_side`.
- `quote` has the best level only. Deeper levels stay in the raw files. Coinbase rows appear when the best level changes; the others appear on every message.
- Coinbase's book is rebuilt across files, so keep the raw files together and convert them in order (the script does this).
- To rebuild a Kalshi book, follow `recorder/README.md`. An empty snapshot is one row with no side.

`data/parquet/_conversion_log.csv` records message counts and any unreadable messages for every file. Keep the raw files; Parquet can always be rebuilt from them.

## Scripts

Each needs converted data in `data/parquet` that covers the last hour of the event.

- `Rscript research/price_event.R KXBTCD-26DEC2600`: our prices next to Kalshi's for one event
- `Rscript research/market_fit_history.R KXBTCD-26DEC2600`: the center, width, and volatility implied by Kalshi's prices through an event (`pricing_core/README.md`)
- `Rscript research/settlement_window.R`: which 60 index values Kalshi's settlement uses
- `Rscript research/e1/e1.R`: experiment E1, how fast Kalshi catches up after BTC moves (below)

Converter tests: `Rscript research/convert/tests/test_decode.R`

## E1: Kalshi's catch-up delay

`e1/e1.R` finds every BTC move in the last hour of each recorded event and reports:

1. **Catch-up curve:** the share of the fair-value change already in Kalshi's mid 0 to 30 seconds later. 1 means fully caught up.
2. **Pretend trades:** what a taker order arriving 50 ms to 2 s after the move would have earned after the fee, using only the size shown at the best price.

How to read it:

- Judge trades by `after_30s`, not `claimed`. `claimed` is always positive, because only trades that looked good are taken.
- Compare the arrival time with the round trip printed at the top. Results from a laptop don't describe the server.
- Intervals (`low`, `high`) need at least 10 events. Trades in the same event are related, so whole events are resampled.
- Decide only with two weeks of data. The move sizes, buckets, and arrival times in `e1/functions.R` are fixed in advance, so don't tune them to the results. Pass an end date to keep the last weeks unseen: `Rscript research/e1/e1.R data/parquet 2027-01-05`.

Not covered: the final minute (too few quotes to fit; that is E3), size beyond the best price, and breakdowns by time of day or book depth. Every row is saved to `data/e1/moves.rds` for those.

Tests: `Rscript research/e1/tests/test_e1.R`
