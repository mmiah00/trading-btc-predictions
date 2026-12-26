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

Tests: `Rscript research/convert/tests/test_decode.R`
