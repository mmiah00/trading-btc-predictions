# Research

Run everything from the project root. Needs `install.packages(c("arrow", "Rcpp", "bit64", "dplyr", "jsonlite", "testthat"))`, plus the recorder's `libsimdjson-dev` and `libzstd-dev`.

## Get new data into R

```bash
research/coverage/update.sh <server-ip>       # all three steps below; run it at least once a week
```

```bash
recorder/deploy/pull.sh <server-ip>           # copy finished files from the server
Rscript research/convert/convert.R            # convert new files to data/parquet
Rscript research/coverage/coverage.R          # which hours are complete (saved to data/coverage_hours.csv)
./recorder/build/verify data/raw              # rebuild Kalshi's books and compare them with REST snapshots (about 1 minute per day recorded)
```

The server keeps raw files for 21 days after archiving them, so pull at least every two weeks or the files are only in cloud storage.

**Long downloads on the laptop:** start them through `research/keep_awake.sh`, which keeps Windows from sleeping while the command runs and lets it sleep normally once the command ends, for example `research/keep_awake.sh Rscript research/flow/download.R --november`. It keeps the computer awake, not the screen, changes no setting and needs no admin rights; closing the lid or choosing Sleep still sleeps, and on battery the battery keeps draining. Downloads resume after a sleep anyway, so it saves time, not data. They stay off the server: it has under 1 GB of memory and runs the recorder.

An hour is **complete** when Kalshi's index has at least 3,590 of its 3,600 one-second values and all 60 that the settlement averages, neither index channel is silent for more than 5 seconds, Kalshi's ticker for more than 30, and Coinbase's and Bitstamp's quotes for more than 60, and the clock is within 1 ms. `all_venues` also asks it of the other five exchanges. Hours in Kalshi's Thursday pause (3 to 5 a.m. New York time) are set aside. The plan's Phase 0 gate needs two weeks of complete hours in a row. Tests: `Rscript research/coverage/tests/test_coverage.R`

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
- `Rscript research/settlement_window.R`: which 60 index values Kalshi's settlement uses (T−60 to T−1 on all 39 events checked)
- `Rscript research/e1/e1.R`: experiment E1, how fast Kalshi catches up after BTC moves (below)
- `Rscript research/e7s/e7s.R`: experiment E7-S, whether exchange prices and order flow predict the index 1 to 60 seconds ahead (below)
- `Rscript research/nowcast/nowcast.R`: which live price is closest to Kalshi's index right now (below)
- `Rscript research/market_test/buckets.R`: the Kalshi comparison broken down by strike position (near, middle, far), with one-contract fees
- `Rscript research/longshot/longshot.R`: experiment E9, whether buying NO on cheap upside strikes pays (below)
- `Rscript research/maker/shadow_report.R [data/shadow_favorite]`: E9-M's (or E10-M's) shadow quoting so far: fill rates and markouts (below)
- `Rscript research/shape/skew.R`: whether a lopsided shape predicts settlements better than the symmetric one (below)
- `Rscript research/ladder/ladder.R`: experiment E4, whether a strike priced out of line with its neighbours pays (below)
- `Rscript research/spike/spike.R`: the spike study, whether Kalshi's prices or width overshoot after a sharp BTC move (below)
- `Rscript research/flow/flow.R`: the flow study, which takers lose money on KXBTCD and so which trades a resting order wants to meet (below)
- `research/backtest/backtest.ipynb`: the backtest notebook: what paper trading's rule made, its hit rate, and how accurate the model's chances are (below)

Converter tests: `Rscript research/convert/tests/test_decode.R`

## The prediction model

```bash
Rscript research/history/update.R       # get the latest history
Rscript research/volatility/e5.R        # past forecasts, which the weekend correction is fitted on
Rscript research/model/trust.R          # how much to trust the model against Kalshi (needs market_test_corrected.rds)
Rscript research/model/fit.R            # fit the model; repeat about once a month
Rscript research/model/predict.R        # predict the next hour and decide
Rscript research/model/predict.R score  # how past decisions have done
```

`predict.R` works from 60 to 5 minutes before the hour. It predicts the settlement price as a range, gives the chance of ending above each strike, and picks at most one strike to buy, because all strikes in an hour are the same bet on BTC. It **never places an order**: each decision is saved to `data/paper_trades.csv`.

- **Center:** Kalshi's index as relayed by Kalshi, read from the recorder's newest file (`nowcast/live.R`). If that isn't readable or is more than 10 seconds old, as on a laptop, the average of Coinbase and Bitstamp is used instead, and the log says which (`center_source`). No direction signal has passed its test yet, so the center doesn't move.
- **Width:** the volatility forecast with volume (`har_volume`, below).
- **Weekend correction:** on weekends BTC usually moves less than its volatility suggests, but sometimes much more, so weekend predictions get fatter tails. `Rscript research/model/calibrate.R` tests this on past months, each corrected using only earlier ones. It helped on weekends at every horizon and hurt slightly on weekdays, so weekdays are left alone.
- **Trust:** the chance used is Kalshi's mid plus 40% of the way to the model's chance. `trust.R` fits that weight on the Kalshi comparison, each month from earlier months only: it ranged from 0.38 to 0.67, and 0.40 on all nine months. Trusted this much, the model about ties Kalshi's mid on months it wasn't fitted on, instead of doing slightly worse.
- **Skipped strikes:** strikes within half a Kalshi width of Kalshi's own center are not traded, because near the money only speed or a direction signal could give an edge, and neither has passed its test. If Kalshi's prices can't be fitted, or are crossed across strikes, nothing is traded.
- **Release hours:** no trade in an hour that contains a CPI report, a jobs report, or an FOMC statement or press conference (`calendar/releases.csv`). BTC moves 6 to 30 times more than usual in the 5 minutes after these, and the volatility forecast doesn't know that yet (see E5 below).
- **Decision:** buy when the trusted chance is higher than the full cost of one contract, including the fee, by at least 1 cent.
- **How many:** one contract per trade, with at most $1 at risk on one event (`fixed` and `event_cap` in `model/functions.R`). At $25 a quarter of the Kelly stake is less than one contract for most edges, so Kelly sizing is switched off until the account is bigger (`fixed = NULL` turns it back on). Kalshi rounds the fee up to $0.0001 on each fill (`research/fees.R`), and every cost here uses that fee.
- **On past prices:** with $25, one contract per trade and Kalshi's real fee (version 6), this traded in about one hour in four. Over six months it made +$6.59 deciding 30 minutes before (+2.5¢ per contract) and −$5.21 deciding 15 minutes before (−2.1¢), and neither is clearly different from zero. The worst day lost $1.62. Treat the results as practice.

`Rscript research/model/direction.R` tests direction signals (experiment E7) on past hours. To pass, a signal must beat "BTC stays where it is" and still work a minute later. `flow.R` does the same for buying and selling pressure on Coinbase, from trades downloaded by `flow_download.R`. Neither found anything that predicts the last 15 minutes.

Every model input is listed in `registry/features.csv` with its exact definition and the rule it must pass, written down before it is tested (`registry/README.md`).

### Paper trading on the server

```bash
research/model/deploy/deploy.sh <server-ip>     # install or update
research/model/deploy/results.sh <server-ip>    # copy the decisions here and score them
```

The server makes two decisions for every hour, 30 and 15 minutes before it settles. They are scored separately, because both bet on the same result. It has no Kalshi key, so it cannot place orders. (The engine's own trading key on the server, in `~/.kalshi-trade`, is read only by the engine's `kalshi_live` and real-money quoting.)

- After refitting the model, run `deploy.sh` again. `predict.R score` reports each model version apart, per contract and in dollars (version 3 added the trust weight, the skipped strikes, and the $25 sizing; version 4 the relayed-index center and the skipped release hours; version 5 one contract per trade; version 6 Kalshi's fee as charged, rounded up to $0.0001 instead of to the cent, in `research/fees.R`).
- The release calendar runs to December 2027. From 45 days before it ends, each decision prints a warning; add the next year's dates to `calendar/releases.csv` and run `deploy.sh` again.
- To pause: `ssh` in and run `sudo systemctl stop kalshi-paper.timer`. Use `start` to resume.
- To see recent decisions on the server: `journalctl -u kalshi-paper -n 40`
- For an alert when decisions stop, make another healthchecks.io check (period 45 minutes, grace 60), and add `PAPER_PING_URL=...` to `recorder/deploy/ops.env`. Then run `recorder/deploy/deploy_ops.sh`.

Tests: `Rscript research/model/tests/test_model.R`

## Backtest and the go-live check

`research/backtest/backtest.ipynb` is an R notebook (open it in VS Code with the **R** kernel, from `Rscript -e 'install.packages("IRkernel"); IRkernel::installspec(name = "ir", displayname = "R")'`). It replays paper trading's exact rule (model version 6) on the market test's quotes and reports what it made, how often its trades won against the hit rate needed to break even, and how often the model's chances came true, against Kalshi's prices and over every hour since January 2025. Rerun it with `jupyter nbconvert --to notebook --execute --inplace research/backtest/backtest.ipynb`.

**Result on February to October 2026 (December 29):**
- **Center:** the history's price (the Coinbase and Bitstamp average) ran about $4 below Kalshi's settlement index in 2026 ($7 above it in 2024), so the backtest adds each month's gap from the 90 days before it, as paper trading centers on the index (`center_offset`). Without it the rule bought NO 86% of the time and looked better at 30 minutes (+2.5¢) than it was.
- **Trades:** centered, 484 trades from May to October. +0.1¢ per contract 30 minutes before (hit rate 46.6% against a break-even of 46.4%) and −1.0¢ 15 minutes before (52.3% against 53.3%). Together −0.4¢ (−3.5 to +2.6), −$1.90 in all. The model expected 2 to 3 points more wins than happened, and trades claiming bigger edges didn't pay more, so its disagreements with Kalshi are mostly noise.
- **Chances:** well calibrated. Over 16,047 hours each group came true within about a point of what it said, and the model called the right side of about 80% of strikes. Kalshi's prices are as accurate: Brier 0.1245 against the model's 0.1248, both calling 82% right. The trusted chance ties Kalshi.
- **Does the model add anything to Kalshi's price?** A forecast-encompassing test (`encompassing`) gives the model a weight of about 0.4 next to Kalshi's mid with hindsight (95% range 0.2 to 0.7), mostly from long shots and heavy favorites; between 25¢ and 75¢ the range includes 0. Fitted month by month, as paper trading must, the trusted chance ties Kalshi's mid (Brier 0.1261 against 0.1260) and sits 0.9¢ from it at the median, less than the spread and fee. So taking Kalshi's price is not a source of profit; the model's use is as fair value for resting orders (E9-M).

**The go-live check** (Decision 54) runs the same rule once on the go-live stretch (events settling December 1 to 28, 2026), with the model refitted on earlier data only. It passes if the average profit per contract after fees, over both decision times, is above zero. The definition is in `golive.R` and was fixed on December 29, before any December result was looked at. **On hold:** with the rule worth about 0¢ on February to October, one month would be a coin flip and would spend the only unused month, so December stays sealed until a candidate looks real on other data.

```bash
Rscript research/backtest/golive.R forecasts    # the model's forecasts for the stretch, fitted on data before December 1
Rscript research/backtest/download.R            # Kalshi's one-minute quotes for those hours (about half an hour)
Rscript research/backtest/golive.R check        # how complete the data is, with no results
Rscript research/backtest/golive.R --final      # once, after the definition is committed; logged in registry/holdout.csv
```

The notebook's Section 4 then shows the saved result. Tests: `Rscript research/backtest/tests/test_backtest.R`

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

## E7-S: the next 1 to 60 seconds

`e7s/e7s.R` asks whether what the exchanges show right now predicts the CF index 1, 5, 10, 30 and 60 seconds later. Every second it uses only data received 0.1 seconds earlier or before, and compares each group of inputs (`registry/features.csv`, ids starting `s_`) with "the index stays where it is".

- **Inputs:** `lead` is how far the exchanges' median price is from the last index value received; `flow` is buying minus selling; `depth` is the size waiting on each side of the book.
- **Score:** the share of the index's moves explained (R²), on days the model wasn't fitted on, with intervals from resampling whole hours. Order flow passes only if it adds to `lead`.
- **Slower system:** everything is repeated with inputs 1 second older, predicting the same moves.
- **Settlement score:** each tested hour is also priced 5 minutes, 1 minute, and 45, 30, 15 and 5 seconds before the close, without and then with the forecast drift, and both are scored against the settlement worked out from the recorded index. To pass, the drift must help at 1 minute and in the final minute, and not clearly hurt at 5 minutes.
- **When it decides:** the test uses Dec 28 to Jan 10. Until those days are recorded it prints development results only, from earlier days. `--final` scores the held-out week (Jan 11 to 17) once.

Each day's inputs are saved in `data/e7s/`, so reruns are quick. After changing an input, change `version` in `e7s/functions.R`.

Tests: `Rscript research/e7s/tests/test_e7s.R`

## BTC history

```bash
Rscript research/history/update.R     # download, or add what is new since last time
Rscript research/history/check.R      # coverage and agreement with Kalshi's official values
```

`update.R` needs no account and is safe to stop and rerun. The first run takes about 30 minutes, because Kalshi allows only about two requests a second. It saves to `data/history`:

- **Candles:** BTC prices and volume per minute from Coinbase and Bitstamp since January 2022
- **Settlements:** Kalshi's official settlement value for each past KXBTCD event since March 2024

```r
source("research/history/history.R")
m <- load_minutes()    # one row per minute
h <- load_hours(m)     # one row per hourly settlement
```

- **Each minute is labeled by when it starts**, so nothing in its row is known until 60 seconds later.
- `settle` is Kalshi's official value where `official` is `TRUE`. Otherwise it is our estimate: the average price in the minute before the close, from both exchanges.
- Minutes with no trades stay `NA`; they are not filled in.

Tests: `Rscript research/history/tests/test_history.R`

## E5: volatility forecasts

`Rscript research/volatility/e5.R` compares five forecasts of how much BTC will move before settlement, made 60, 30, 15, and 5 minutes ahead. Models are refitted every month on earlier months only.

| Model | Uses |
|---|---|
| `ewma` | A 30-minute-half-life average; the simple benchmark |
| `har` | Volatility over the past 5 minutes, 15 minutes, hour, day, and week |
| `har_season` | The same, adjusted for time of day and weekends |
| `har_volume` | `har_season` plus forecast trading volume |
| `volume_clock` | Forecast volume times forecast volatility per BTC traded |

Results stop at November 1, 2026. The later weeks are for one last check, after the choice of model is settled: add `--final`, and don't change the models afterwards because of what it shows.

These scores compare models with each other. They say nothing yet about beating Kalshi's prices.

### Release hours

`calendar/releases.csv` lists every CPI report, jobs report, FOMC statement, and FOMC press conference from 2022 to 2027, with times in New York time (from the BLS and Federal Reserve schedules). `Rscript research/calendar/check.R` checks the dates against BTC itself: in the 5 minutes after a release, BTC moved more than on the 20 previous ordinary weekdays at the same clock time by a median of 30× for CPI, 15× for jobs, 15× for the FOMC statement, and 6× for the press conference. The day before and the day after look ordinary.

`Rscript research/volatility/releases.R` tests widening the forecast before each release by how much past releases of the same kind moved BTC (`w_release` in the registry). Both versions tried failed their rule. Across release hours the width was far closer to right (outcomes beyond 2 widths fell from 19% to 3%), but it overshot for FOMC and CPI, and the overall gain was not clearly above zero. So release hours are skipped instead of traded with a wider forecast.

`Rscript research/volatility/season.R` tests a smaller change (`w_season_v2`): fitting the time-of-day pattern without release days, which otherwise make ordinary weekdays look busier at 8:30 and 2:00 ET. It narrowed those hours by 1.5% and the gain was not clearly above zero, so it failed too.

Tests: `Rscript research/volatility/tests/test_volatility.R`, `Rscript research/calendar/tests/test_calendar.R`

## Nowcast: where the index is now

The settlement is an average of Kalshi's index, but that index is computed from exchanges we can't all see. `nowcast.R` compares live prices with the index at the same moment, over 39 hours of recordings:

| Source | Average error | Typical error | Within $5 |
|---|---|---|---|
| Kalshi's relayed index | −$0.04 | $1.59 | 98% |
| Coinbase and Bitstamp average | +$1.89 | $3.52 | 80% |
| Median of all exchanges recorded | +$1.81 | $3.56 | |

Kalshi's own relay is far closer, so the model centers on it. The exchange average runs about $2 high, mainly because Bitstamp and Coinbase trade above the index; on the settlement average that is about 0.4 basis points.

## E9: the longshot bias

A published study of daily KXBTCD markets found that upside strikes priced 2 to 35 cents settled YES about 3 points less often than their price said. E9 tests whether the hourly markets do the same, by buying one NO contract on every such strike 30 and 15 minutes before settlement, at the price shown, paying the one-contract fee. It needs no model.

```bash
Rscript research/longshot/download.R    # every event from February to November 2026; about 5 hours, safe to stop and rerun
Rscript research/longshot/longshot.R    # the registered test, February to October
```

The rule (`b_longshot_taker` in the registry) was fixed before any of these prices were looked at. November is downloaded but kept for one confirmation run, only if the test passes (`--confirm`, logged in `registry/holdout.csv`). The resting-order version waits for two weeks of recorded order books.

**Result (December 28, 2026): rejected.** Over 35,136 qualifying strikes on 6,382 events, buying NO made −0.21¢ per contract after fees (−0.73 to +0.29). The bias is real, since YES settled 0.8 to 2.3 points less often than its mid in every band and at both checkpoints, but half the spread plus the fee costs about as much. The resting-order version, which pays neither, is still to be tested. November not used.

Tests: `Rscript research/longshot/tests/test_longshot.R`

## E9-M and E10-M: resting orders, in shadow

E9-M rests one YES ask per hour on a cheap upside strike, priced from the model's own probability p₁, and scores fills by markouts (plan Section 13; `b_longshot_maker` in the registry). E10-M rests one order per hour buying the favorite at 66–90¢, a YES bid or a YES ask, 60 to 30 minutes before settlement (`b_favorite_maker`). Before any money is at risk, the engine runs both rules on each settled hour's recorded data (`engine/README.md`, "Shadow quoting"). The report reads their CSV files:

```bash
engine/deploy/pull_shadow.sh <ip>            # copy them from the server to data/shadow_maker and data/shadow_favorite
Rscript research/maker/shadow_report.R                          # E9-M
Rscript research/maker/shadow_report.R data/shadow_favorite     # E10-M
```

It shows, for a generous and a strict fill assumption: the share of hours that filled (each needs about a quarter), the markouts at 0, 10, 60 and 300 seconds and at settlement, by time left and session, fills that came while a cancel was in flight, and how orders ended. Markout is d·(100·p₁ − price) in cents, d = +1 for a YES bid and −1 for a YES ask, with no maker fee. For E10-M it adds the markouts by side and how often the p₁ margin alone stopped a quote (the shadow week's question, plan Section 13). It is not pass or fail.

Tests: `Rscript research/maker/tests/test_maker.R`

## Spike study: after a sharp BTC move (exploration)

`spike/spike.R` asks whether, after a sharp BTC move, Kalshi's prices go past fair value and come back (traders chasing long shots), whether Kalshi's width stays too wide, and whether BTC itself gives part of the move back. It is an exploration of February to October 2026, not a registered test: it decided whether any of the three was worth registering and confirming on November. It uses data already downloaded: BTC minutes, the market test's one-minute candles and E9's. A jump is a 5-minute move of at least 3 (or 4, 5) standard deviations against the day before, the first in an hour, outside release hours. Such moves are common: 1.9% of minutes at 3 standard deviations, where a bell curve gives 0.27%.

**Result (December 29, 2026): nothing to register** (registry rows `k_spike_overshoot`, `k_spike_width`, `d_spike_reversal`).
- **Kalshi's center never goes past fair value.** A minute after a 3 standard deviation jump it is 0.024 of its widths behind (−0.034 to −0.015, 290 jumps), against 0.014 after quiet minutes, and it catches up over about 10 minutes.
- **Long shots aren't extra overpriced after a jump.** A minute after an upward jump, selling YES at the ask on strikes priced 2 to 35¢ made +2.44¢ at settlement (−0.73 to +5.31), against +1.89¢ (+1.28 to +2.50) after quiet minutes, and −0.12¢ after 4 standard deviation jumps. Their mids fall faster in the next few minutes, but the settlement doesn't bear out a higher price. So a markout against the mid would flatter a resting order here; E9-M scores against p₁.
- **Kalshi's width is right after a jump.** It widens by about a fifth, and the settlements spread out accordingly: a mean square of 1.00 to 1.11 in Kalshi's widths 1 to 5 minutes after, where a right width gives 1.00. Kalshi is too narrow only in the jump's own minute.
- **BTC neither reverses nor continues reliably.** Over 6,383 hours, its move to the settlement in the jump's direction was −0.07 of a width after 3 standard deviation jumps (−0.16 to +0.02).

Tests: `Rscript research/spike/tests/test_spike.R`

## Flow study: who takes liquidity, and who loses (exploration)

`flow/download.R` downloads every trade in every market that traded in the market test's 1,498 sampled hours (February to October 2026) from Kalshi's historical trades API, with the side the taker was on: 20,972,550 trades and 1.94 billion contracts, matching Kalshi's reported volume to 100.0% (about three and a half hours, 833 MB). `flow/flow.R` scores each trade at settlement: the taker's profit after Kalshi's fee, and the resting order's, which is the opposite before the fee (no maker fee on KXBTCD). Weighted by contracts; 95% intervals resample whole days. The groupings were fixed before the results: side, price paid, trade size, minutes before settlement, time of day, and after a BTC jump. It is an exploration, not a registered test.

**Result (December 29, 2026):**
- **Takers lose 1.30¢ per contract after fees (−1.46 to −1.14); resting orders earn +0.27¢ (+0.10 to +0.42).** Kalshi's fee takes most of what takers lose.
- **Resting orders earn on the cheap side and lose on favorites.** Where the taker paid 10–35¢ for its side, resting orders made +0.9 to +1.6¢ at every time within the hour; where it paid 65¢ or more, they mostly lost, up to 1.5¢. This is the long-shot bias seen from the trades.
- **Early trades are the least informed.** Resting orders made +0.52¢ (+0.18 to +0.89) 45 to 60 minutes before settlement, falling steadily to −0.09¢ in the last 5 minutes, and +1.15¢ (+0.49 to +1.80) on the 7% of contracts traded more than an hour ahead (the markets open up to a day early). On the cheap side: +1.28¢ 30 to 45 minutes before, +1.60¢ 45 to 60 minutes before, and +3.69¢ more than an hour ahead.
- **No size, jump or session pocket to speak of.** Trades of every size lost about the same; trades after a BTC jump were like the rest. Evenings and weekends were a little better for resting orders (+0.56¢, +0.52¢) than US hours (+0.13¢) and overnight (−0.21¢).
- **E9-M's slice** (takers buying YES at 3 to 20¢ on strikes above BTC's price, 60 to 10 minutes before): resting orders made +0.63¢ (−0.85 to +1.99). Selling at the ask at a random minute made about +1.9¢ in the spike study, so the fills that really happen keep about a third of that: being filled just before the price moves takes the rest.

**Registered test `b_cheap_side_maker`** (December 29, 2026): resting orders filled where the taker paid at least 10 and under 35¢ for its side, 30 to under 60 minutes before settlement, earn more than 0 per contract at settlement, with a 95% interval resampling whole days above 0. On the sampled hours that slice made +1.46¢ (+0.49 to +2.45), flattered by having been picked after looking. Stage 1 runs on the roughly 4,900 other events settling February to October, whose trades no test has read; only if it passes does stage 2 run once on November (logged in `registry/holdout.csv`). A pass at both leads to a registered maker test that quotes the cheap side early in the hour; it trades nothing by itself.

**Stage 1 result (December 31, 2026): passed.** +1.49¢ per contract (+0.91 to +2.04) over 4,901 events on 273 days, about what the sampled hours showed. Moving each limit 20% either way changed little (+1.30 to +1.53¢, all passing), and every calendar month was positive, though June, July and October's intervals reached below zero. One time of day went the other way: events settling 8 a.m. to noon New York time lost −1.71¢ (−3.06 to −0.31; 834 events), when US economic data comes out and stocks open, so takers then likely know something. The other five 4-hour blocks were positive, best 4 to 8 p.m. (+3.94¢). The plateau checks (Decision 90) therefore don't hold; they don't decide this test, registered the day before they existed, but they would fail a test registered now. November printed the six 4-hour blocks beside its verdict, not part of it, to see whether the morning loss repeats (added before any November trade was read).

**November result (December 31, 2026): passed, so the test passed both stages.** +1.94¢ per contract (+0.60 to +3.20) over 703 events on 31 days. Events settling 8 a.m. to noon New York time made −0.21¢ (−3.39 to +3.00): below zero again, though too few events to say much alone, and the only block below zero in both stretches. 8 p.m. to midnight was −0.34¢ in November after +1.20¢ before; the other four blocks were positive, best noon to 4 p.m. (+6.02¢). Next is a maker test that buys the favorite with resting orders 60 to 30 minutes before settlement, E10-M (`b_favorite_maker`, registered January 1, 2027; plan Section 13 and Decision 94). `Rscript research/robustness/e10m_stops.R` gives its groundwork on February to October: the slice by settlement hour (9 and 10 a.m. New York lost; 1 to 7 p.m. made +3.5 to +4.8¢), one contract per strike at its first trade (+1.59¢, +1.25 to +1.93, against +1.88¢ over every trade), and how often a $3 daily pause and a $10 total stop would fire (the $10 stop ends 4–5% of working tests with 1¢ of extra adverse selection).

```bash
Rscript research/flow/download.R --stage1       # every other event settling February to October (about ten hours)
Rscript research/flow/cheap_side.R stage1       # the stage 1 verdict
Rscript research/flow/download.R --november     # November's trades (about two hours; reads no result)
Rscript research/flow/cheap_side.R november     # once, only after stage 1 passed (needs November's trades downloaded)
```

The report loads every trade at once and peaks at about 7 GB of memory. Tests: `Rscript research/flow/tests/test_flow.R`

## E4: one strike out of line

Kalshi's prices across strikes usually follow a smooth curve. E4 asks whether a strike that breaks from its neighbours is mispriced, often a quote left behind after the others moved, by enough to pay the fee. It needs no model.

At each minute from 55 to 5 before settlement, `research/ladder/ladder.R` fits Kalshi's curve to the ladder. It then prices each strike from the curve plus how far its two neighbours sit from it, so a smooth tilt across many strikes (such as the longshot bias E9 tests) cancels out. It buys one contract on the cheap side when the gap beats the fee by a cent for two minutes in a row and the neighbours agree with each other. At most one trade per event. It uses the market test's 1,500 sampled events, February to October (`e4_kink` in the registry).

**Result (December 27, 2026): rejected, not decisively.** Out-of-line strikes were rare: 122 trades in 1,497 events, +3.1¢ per contract after fees with an interval from −2.9 to +9.3¢. It held a minute later (+2.5¢) and in both halves, but there were too few trades to tell. Checking it properly needs more events, under a new registry row.

Tests: `Rscript research/ladder/tests/test_ladder.R`

## Skew: are BTC's moves lopsided?

The model's shape is symmetric: a move of 2 widths up is as likely as one down. `Rscript research/shape/skew.R` tests a skewed version (`sh_skew` in the registry), which stretches one side and shrinks the other by a factor g while keeping the same center and width. g = 1 is the current shape; below 1, big drops are more likely than big rises. Each month's g is fitted on earlier months only, from January 2025 to October 2026, on top of the weekend correction, and scored by the settlement log score.

It matters for E9 too. If BTC's big upside moves really are rarer, the market's low prices on upside strikes are partly right, and our symmetric shape overprices them. The script also prints how often settlements landed more than 1, 1.5 and 2 widths up or down, against what each shape says.

**Result (December 27, 2026): rejected.** On 16,051 hours the gain was −0.0000 (−0.0001 to +0.0001), and the fitted g was 0.97 to 1.00. Settlements went beyond 2 widths 2.3% of the time in each direction. BTC's hourly moves are not measurably lopsided, so the shape stays symmetric, and an upside longshot bias in E9 would be about how Kalshi prices those strikes rather than about BTC.

November was not used; it would only have been used for a confirmation run after a pass (`--final`, after `research/volatility/e5.R --final`).

Tests: `Rscript research/shape/tests/test_shape.R`

