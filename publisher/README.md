# Dashboard publishers

What the dashboard shows comes from here. They run on the server beside the recorder and paper trading, only read their files, never trade, and send everything through the dashboard's Worker, which checks each message and file against the data contract (`dashboard/src/data/schema.ts`) before a visitor can see it.

| Part | Runs | Sends |
|---|---|---|
| `live/` (C++), `where-btc-publisher.service` | Always | The forecast every second, the Bitcoin price every 10 seconds, the 24-hour price line every 5 minutes, the settled signals every minute |
| `forecast.R`, `where-btc-forecast.timer` | Every 5 minutes, at :00:25, :05:25 ... | Nothing itself: writes the model's forecast for the live publisher |
| `reports.R`, `where-btc-reports.timer` | At :06:10 and :21:10 | The paper record (`portfolio.json`) every run, the calibration once a day after the New York day ends; writes the settled signals for the live publisher |

## How the forecast is made

`forecast.R` runs the model exactly as paper trading's `predict.R` does (same model file, candles, calendar and relayed index) and writes `forecast.json`: the variance of the log change to the settlement, the width and tail corrections for this hour, and the shape's quantiles. It runs from 60 to 5 minutes before each hour and logs every forecast to `forecast_log.csv` for the calibration report.

The live publisher turns that into the page's forecast every second. It centers the forecast on the exchanges' price, the middle of Kraken's, Gemini's and Bitstamp's quotes, not on the settlement index Kalshi relays: the index needs a licence to show (`docs/APPROVALS.md`, kept local). Paper trading and the engine still center on the index, so the page's center can be a few dollars from theirs.

Between R's runs it uses the pricing core: a constant variance per second, chosen so the pricing core gives R's variance at R's moment, and the settlement's 60-print average, which makes it narrow properly in the final minute. The "prints" there are the exchanges' price, sampled once a second. Checked on December 27's files, centered on the index as it was then: at 15:05:25 the width was $266.08 against R's $267.11 for 25 seconds earlier. The width scales with the center, so a few dollars between the two prices changes it by about 0.01%.

- No forecast for over 11 minutes (two runs missed): the page shows the forecast as off.
- No exchange quote for 10 seconds: no forecast is sent, and the page says "Delayed".
- An hour with a scheduled release: shown as halted, as paper trading skips it.
- The page's price is the middle of Kraken's, Gemini's and Bitstamp's quotes from the last 30 seconds. The 24-hour line and change come from the same price. At each start the publisher reads a day of Kraken's quotes to rebuild the line (Bitstamp's book is too big to read a day of each time), so after a restart the older points are Kraken's price alone. The publisher never reads the index.

## Build, test and try it

Needs what the recorder needs (`cmake ninja-build libboost-dev libssl-dev libsimdjson-dev libzstd-dev`). From the repository root:

```bash
cmake -S publisher/live -B publisher/live/build -G Ninja && cmake --build publisher/live/build
publisher/live/build/publisher_tests           # files, parsers, forecast, messages
Rscript publisher/tests/test_publisher.R       # the R side
```

On recorded files:

```bash
FORECAST_NOW=2026-12-27T15:05:25Z PUBLISHER_STATE=/tmp/pub RECORDER_DATA=data/raw Rscript publisher/forecast.R
publisher/live/build/where_btc_publisher --print --replay 2026-12-27T15:04:00Z --seconds 600 \
  --data data/raw --state /tmp/pub > /tmp/pub/messages.jsonl
(cd dashboard && node scripts/check-publisher.ts messages /tmp/pub/messages.jsonl)   # every message against the contract
REPORTS_NOW=2026-12-28T18:00:00Z PAPER_LOG=... PUBLISHER_STATE=/tmp/pub Rscript publisher/reports.R --no-upload
```

Without `--print`, `--replay` sends the replay to a relay at its own pace: start the local one with `npm run live:relay` in `dashboard/`, then run with `RELAY_URL=http://127.0.0.1:8787` and `PUBLISH_TOKEN` from `dashboard/.dev.vars`.

## On the server

`deploy/deploy.sh <ip>` builds and tests the publisher, copies it and the R scripts, installs the three units, runs each R job once, and starts everything. It needs paper trading installed and `dashboard/.preview.env` filled in; it copies only the four settings the server needs into `~/publisher/publisher.env` (readable by its user alone). It doesn't restart the recorder or paper trading, and checks that the recorder kept running. Installed December 28, 2026; run it again after changing anything here (a minute after `npm run deploy` if the Worker changed too).

| Where | What |
|---|---|
| `~/publisher/` | The live publisher and its settings |
| `~/paper/publisher/` | The R scripts; they run in `~/paper` and use paper trading's research files and model |
| `~/paper/data/publisher/` | `forecast.json`, `forecast_log.csv`, `signals.json`, `portfolio.json`, `calibration.json`, settlement and candle caches |

The publisher has a read-only view of the system, a 100 MB memory cap (it uses about 40 MB) and lower priority than the recorder. The R jobs wait while paper trading is deciding, so the two never share the memory. It logs one line a minute:

```bash
journalctl -u where-btc-publisher -n 5 -o cat
journalctl -u where-btc-forecast -u where-btc-reports -n 10 -o cat
```

If the connection drops it tries again after 1, 2, 4 ... 30 seconds, and sends the full state when it's back. A refused token or a Cloudflare Access refusal is said plainly in the log.
