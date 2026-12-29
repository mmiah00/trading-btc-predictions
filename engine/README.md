# Order engine

Will place and track orders on Kalshi, first on the demo exchange and later with real money. Only the demo exchange's address is in the code, so nothing here can trade real money.

It also prices every strike of the next settlement once a second from the model, and writes what it saw and computed to the model tape (`kalshi_engine`, below). That part holds no key and sends no orders.

## Build and test

Needs `cmake libboost-dev libssl-dev libsimdjson-dev`, the same as the recorder.

```bash
cmake -S . -B build && cmake --build build
./build/engine_tests ../research/calendar/releases.csv
./build/pricing_tests
cmake -S . -B build -DSANITIZE=ON    # also catches memory errors; slower
```

## Parts

| File | What it does |
|---|---|
| `money` | Prices in units of 1/10,000 dollar and counts in hundredths of a contract, so there is no rounding error. Reads and writes Kalshi's strings (`"0.5600"`, `"1.00"`). The taker fee as Kalshi charges it, and rounded up to the cent for the risk limits. |
| `schedule` | Decides when orders may be open: within the last hour before settlement, never in the final minute, never in an hour with an economic release, and not during Thursday's 3–5 a.m. ET pause (resting orders may stay). Reads `research/calendar/releases.csv` and stops trading when the calendar runs out. |
| `orders` | Follows each order from intent to filled, canceled or rejected. Kalshi's word always wins. Out-of-date updates are ignored, and a fill seen twice counts once. An order whose fate is unknown (a timeout or server error) counts as filled until Kalshi says otherwise. |
| `risk` | Checks every order before it goes out: one contract at most, at most $1 at risk on one event, $2 across all events, enough cash, a taking order no larger than a quarter of the size shown in the book, and a halt after losing $25 in a New York day. |
| `tokens` | Kalshi's rate limit (orders cost 10 tokens, cancels 2). Keeps a reserve so cancels still go through when orders have used up the budget. |
| `kalshi_json` | Builds order requests and reads Kalshi's replies, order updates and fills. Says what a reply means: accepted, rejected, unknown (look it up, don't resend), rate-limited or paused. |
| `ledger` | Writes every step to a journal on disk before acting on it, and rebuilds the orders from it after a restart. A line cut short by a crash is skipped; it was never acted on. |
| `signer` | Signs each request with the API key (Ed25519 or RSA), as the recorder does. Refuses a private key that other users on the computer can read. |
| `rest` | HTTPS requests to Kalshi over kept-alive connections. A read that fails or is rate-limited is tried again; an order request never is, since its outcome must be looked up. |
| `kalshi_book` | Rebuilds Kalshi's order book for each strike from the recorded snapshots and changes, and keeps the list of strikes for each hour. A book stops being trusted after a lost message or an impossible change, until the next snapshot. |
| `pricer` | Each second, p₁ for every strike of the event settling next: the chance the settlement average ends above it, from the model's forecast and the relayed index alone, never Kalshi's prices. Uses the same formula as the dashboard publisher (whose `tail`, `market` and `forecast` files it builds on). Says why it can't price (no index, a stale forecast, no strikes) and when it shouldn't trade (final minute, release hour). |
| `tape` | Writes one line per second to the model tape: the inputs, their ages, the forecast used, and p₁ beside Kalshi's bid and ask for each strike that matters. Same file format as the recorder: one zstd file per UTC hour, `.part` while open. |
| `params_log` | Reads `forecast_log.csv`, so a replay uses the forecast that was current at each moment. |

Taking orders are immediate-or-cancel. Resting orders are post-only, have an expiry time, and are canceled if Kalshi pauses trading.

## Demo tool

`build/kalshi_demo` drives the demo exchange by hand. It reads the demo key from `~/.kalshi-demo/` (`key_id`, `private_key.pem`, readable only by you) and keeps its journal in `data/engine/demo_journal.jsonl`.

```bash
./build/kalshi_demo balance                                  # cash, in total and on each shard
./build/kalshi_demo fund-shard 25                            # API orders only spend cash on the market's shard (2 for KXBTCD)
./build/kalshi_demo markets                                  # the next hour's strikes with bids and offers
./build/kalshi_demo rest KXBTCD-26DEC2718-T49699.99 yes 1 5  # rest 1 YES contract at 1¢ for 5 minutes
./build/kalshi_demo take KXBTCD-26DEC2718-T49899.99 yes 1    # take 1 YES contract at 1¢ or better
./build/kalshi_demo cancel ID                                # our client ID or Kalshi's order ID
./build/kalshi_demo cancel-all                               # the kill switch, then a check that nothing rests
./build/kalshi_demo sync                                     # bring the journal up to date with Kalshi
```

Every order passes the risk checks and is written to the journal before it is sent. A request that gets no reply is looked up, never resent.

Kalshi charges a direct member's fee rounded up to $0.0001 on each fill (`money::taker_fee_e4`), not to the cent. The risk limits use the cent-rounded fee (`taker_fee_cents`), which is never smaller.

## Pricing and the model tape

`build/kalshi_engine` runs the pricing each second and writes the tape (plan Decisions 21 and 84). It reads the recorder's files and the model's `forecast.json`, as the dashboard publisher does.

```bash
./build/kalshi_engine                    # live: ~/engine/data/engine_tape/<date>/engine_tape_<hour>.jsonl.zst
./build/kalshi_engine --replay 2026-12-28T20:00:00Z --seconds 3600 \
    --data DIR --params-log forecast_log.csv --print     # a recorded hour, as fast as it can, tape on stdout
```

Options: `--data` (the recorder's files, default `~/recorder/data/raw`), `--params` (default `~/paper/data/publisher/forecast.json`, reread when it changes), `--params-log` (for replays), `--tape` (default `~/engine/data`). A replay sees at each second only what had been received by then, so it gives the same tape the live engine would have written.

The tape is about 0.5 MB per hour compressed (about 5 MB as text), around 12 strikes a second.

On the server it runs as `kalshi-engine.service`, installed or updated with `deploy/deploy.sh <ip>` (it builds without sanitizers in `build-deploy`, runs the tests, and checks that the recorder and the publisher kept running). The tape goes to `~/engine/data/engine_tape`; the recorder's archive job copies finished hours to Azure, and its health check alerts if the engine stops or its tape goes stale. To see it: `journalctl -u kalshi-engine -n 5 -o cat` (one summary a minute).

Two things to know:

- **Live inputs can be about 5 seconds late.** The recorder flushes its files every 5 seconds. The tape records each input's age. Live quoting will need the engine's own WebSocket connection, which comes with the private feeds.
- **The recorder's book files skip sequence numbers.** Kalshi numbers its acknowledgments in the same sequence as book messages, and the recorder writes those only to `recorder_events`. So when reading files, a jump in the numbers is not a lost message; the engine uses the recorder's own `gap` events instead.

## Still to build

The private WebSocket feeds for fills and order updates (and the engine's own book feed, so quotes aren't 5 seconds late), matching our records against Kalshi's at start-up, order groups, quoting (E9-M), and the rest of the demo tests in `docs/TRADING-MECHANISM.md` Section 11.
