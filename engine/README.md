# Order engine

Places and tracks orders on Kalshi: on the demo exchange with play money, and on the real exchange only through `kalshi_live` and `kalshi_engine --quote --real-money` ("Real money", below). Both first ask Kalshi for the account's keys and refuse unless their key can place and cancel orders but can't move money or make keys (only the `read` and `write::trade` permissions, plan Decision 88). Everything else uses the real exchange's read-only market data address, where `rest` refuses anything but GET before sending.

It also prices every strike of the next settlement once a second from the model, and writes what it saw and computed to the model tape (`kalshi_engine`, below). That part reads market data and sends no orders. With `--quote` it also runs E9-M with real orders, and with `--strategies e9m,e10m` E10-M beside it: on the demo exchange, and on the real one only with `--real-money`, once the plan's Section 14 prerequisites pass ("Live quoting", below).

## Build and test

Needs `cmake libboost-dev libssl-dev libsimdjson-dev`, the same as the recorder.

```bash
cmake -S . -B build && cmake --build build
./build/engine_tests ../research/calendar/releases.csv
./build/pricing_tests
./build/shadow_tests
./build/account_tests
./build/market_feed_tests
./build/quoter_tests
cmake -S . -B build -DSANITIZE=ON    # also catches memory errors; slower
```

## Parts

| File | What it does |
|---|---|
| `money` | Prices in units of 1/10,000 dollar and counts in hundredths of a contract, so there is no rounding error. Reads and writes Kalshi's strings (`"0.5600"`, `"1.00"`). The taker fee as Kalshi charges it, and rounded up to the cent for the risk limits. |
| `schedule` | Decides when orders may be open: within the last hour before settlement, never in the final minute, never in an hour with an economic release, and not during Thursday's 3–5 a.m. ET pause (resting orders may stay). Reads `research/calendar/releases.csv` and stops trading when the calendar runs out. |
| `orders` | Follows each order from intent to filled, canceled or rejected. Kalshi's word always wins. Out-of-date updates are ignored, and a fill seen twice counts once. An order whose fate is unknown (a timeout or server error) counts as filled until Kalshi says otherwise. |
| `risk` | Checks every order before it goes out, with its limits as shares of the basis (plan Decision 95; the amounts are at $25): at most 4% at risk on one event ($1), 8% across all events ($2), enough cash, a taking order no larger than a quarter of the size shown in the book, at most 100 contracts in one order (a guard against a wrong balance reading), and a halt after losing 100% in a New York day ($25, counted from each event's result, which `quote_loop` gives it). Until the basis is set, it refuses every order. |
| `tokens` | Kalshi's rate limit (orders cost 10 tokens, cancels 2). Keeps a reserve so cancels still go through when orders have used up the budget. |
| `kalshi_json` | Builds order requests and reads Kalshi's replies, order updates and fills. Says what a reply means: accepted, rejected, unknown (look it up, don't resend), rate-limited or paused. Reads Kalshi's list of the account's API keys, and `trading_key_problem` says why a key may not trade real money: it must have `read` and `write::trade` and no other write permission. |
| `ledger` | Writes every step to a journal on disk before acting on it, and rebuilds the orders from it after a restart. A line cut short by a crash is skipped; it was never acted on. It also keeps the basis, the account's balance at the test's first start that every size, limit and stop is a share of (written once), each settled event's realized result, and, while quoting, holds an event our orders filled on until its result is recorded. |
| `account_state` | Applies the private WebSocket channels (`fill`, `user_orders`, `market_positions`, `order_group_updates`) to the journal, a table of positions and the engine's order groups, and compares the journal with Kalshi's records: positions per market, and fills that add up to what each order reports. Notes orders and fills that aren't the engine's, and keeps every order group trigger. No network, so it is tested offline. |
| `signer` | Signs each request with the API key (Ed25519 or RSA), as the recorder does. Refuses a private key that other users on the computer can read. |
| `rest` | HTTPS requests to Kalshi over kept-alive connections. Reads go to Kalshi's separate read host, everything else to the main one. A read that fails or is rate-limited is tried again; an order request never is, since its outcome must be looked up. Three addresses: the demo exchange; the real exchange's market data, which is read-only (anything but GET throws before sending); and the real exchange's trading address, used only by `kalshi_live` and real-money quoting. Each reply notes whether it came on a kept-alive connection. |
| `sync` | Brings the journal up to date from Kalshi's REST records (orders, fills, positions, cash), cancels one order (naming its market, so Kalshi sends the cancel to the right exchange shard), makes, triggers, resets and deletes order groups (naming their shard), and the kill switch: Cancel All, trigger every order group, then check and cancel what's left. Also finds the calling key in Kalshi's list of keys (`own_key`). |
| `ws` | One signed WebSocket connection to Kalshi that reconnects by itself (with growing pauses) and drops a connection that goes quiet for 30 seconds. |
| `account` | The engine's live view of its account: the restart procedure (kill switch, delete old order groups, connect, subscribe, then rebuild from REST and compare with the journal), the same check after every reconnect and every minute, one order group per event with a limit of `group_limit` contracts, which the quoting engine sets from the basis to the most one order could take (1 at $25; deleted once the event settles), the kill switch while running, and `ready()`, the gate for new orders. A triggered group or the kill switch halts the account until a person restarts the engine. While quoting it also runs the cash check (`reconcile`) at start and about hourly while nothing rests; a difference seen twice stops trading until a restart. |
| `reconcile` | The cash check, with no network: between two readings of shard 2's cash, every change must be one of Kalshi's own fills (the price of the side given plus the fee), settlements ($1 a contract that won) or shard transfers, to $0.0001; and each event's result in the journal must match Kalshi's settlement. Tested offline and on the demo account's whole history. |
| `kalshi_book` | Rebuilds Kalshi's order book for each strike from the recorded snapshots and changes, and keeps the list of strikes for each hour. A book stops being trusted after a lost message or an impossible change, until the next snapshot. |
| `market_feed_state` | The engine's own feed of Kalshi's books and the relayed index, without the network: subscribes to the wanted markets' books and to the index, adds new markets once Kalshi has acknowledged the subscription, counts sequence numbers on every message (acknowledgments take numbers too), and after a jump in the book subscription distrusts every book and asks for fresh snapshots (at most one request every 5 seconds). A book still untrusted 5 seconds after it was asked for is asked for again. Markets closed over an hour ago are forgotten, so a process running for weeks doesn't grow. Tested offline. |
| `market_feed` | Runs `market_feed_state` on a WebSocket of its own: the market list from REST every minute and each second from 1 to 5 seconds after each hour (then at 10), since an hourly event's markets open on the hour (the new event was listed 3 seconds after on Dec 29) (KXBTCD markets settling within 2 hours), a reconnect after any error from Kalshi, and `check_book`, which compares one book with Kalshi's REST copy as the recorder does. Used by `kalshi_engine --feed kalshi`. |
| `pricer` | Each second, p₁ for every strike of the event settling next: the chance the settlement average ends above it, from the model's forecast and the relayed index alone, never Kalshi's prices. Uses the same formula as the dashboard publisher (whose `tail`, `market` and `forecast` files it builds on). Says why it can't price (no index, a stale forecast, no strikes) and when it shouldn't trade (final minute, release hour). |
| `tape` | Writes one line per second to the model tape: the inputs, their ages, the forecast used, and p₁ beside Kalshi's bid and ask for each strike that matters. Same file format as the recorder: one zstd file per UTC hour, `.part` while open. |
| `params_log` | Reads `forecast_log.csv`, so a replay uses the forecast that was current at each moment. |
| `feeds` | Reads the recorder's streams that pricing needs (index, market list, books, lost-message reports) up to a given moment. Shared by `kalshi_engine` and `kalshi_shadow`. |
| `maker` | The maker rules. E9-M: which strike to rest one YES ask on (above the expected settlement, 3–20¢, at least p₁ + m, join only), the margin m = max(1¢, 2·Δ·σ$·√(L + D)), and when to cancel (data, the 10-minute cutoff, p₁ within m/2, outbid). E10-M, the same machinery with other settings: the favorite from either side of the book, a YES bid of 66–90¢ at most p₁ − m or a YES ask of 10–34¢ at least p₁ + m, at any strike, from 60 to 30 minutes before settlement, never for the 8:00–11:00 settlements in New York, skipping strikes another rule holds. It only decides; the shadow and the live engine both use it. |
| `quoter` | One strategy's order decisions from the pricing snapshot and the journal, with no network (E9-M's and E10-M's settings; each touches only orders whose client IDs begin with its prefix, `e9m-` or `e10m-`): rest one order per event (a YES ask is a NO bid, a YES bid buys YES) of as many whole contracts as the event's share of the basis buys at its price, fee included (one at $25; none if it buys none), keep what is left of a partly filled order resting, wait on an order that is sent, unanswered or being canceled, cancel when the rule, the schedule, a pause, the feed or the account says so, or when a strategy it gives way to takes the strike (E10-M to E9-M), renew the 60-second expiry 30 seconds before it lapses (never past the rule's cutoff), and no more orders in an event after a fill. Also the quote log's lines, with marks 10, 60 and 300 seconds after each fill. Tested offline. |
| `stops` | Each strategy's loss stops, with no network (plan Decisions 80, 93, 94 and 95), counting only its own results: each event's realized result from the strategy's fills and its markets' results; a pause until New York midnight once a New York day's results reach −12% of the basis (−$3 at $25); the total stop at −40% (−$10); no quotes until the basis is known; and no quotes while a filled event's result is still unknown 30 minutes after its close. Tested offline. |
| `quote_loop` | Runs each strategy's `quoter` and sends what it decides, one request at a time per strategy: the event's order group from `account`, the risk gate and the journal with nothing awaited between them (so each strategy's order is checked against the other's), then the order; an unclear answer is looked up, never resent. Renews with an expiry-only amend, which keeps the order's place in the queue. Reads Kalshi's exchange status every 30 seconds, and runs the kill switch when the engine stops. Every 20 seconds it looks up the result of each settled event our orders filled on and records each strategy's result, all at once; each tick it checks each strategy's loss stops. A strategy at its total stop cancels and quotes no more; once every strategy running is there, the kill switch runs. |
| `probe` | The cancel-latency probe's parts that need no network: where a 1¢ bid can rest without filling (on the next event with 15 minutes left, the strike with the highest YES bid, if it is 30¢ or more) and the median and 95th percentile by nearest rank. Tested offline. |
| `shadow` | Runs a rule on recorded data with no orders and fills the hypothetical orders from the trades that followed, under a generous and a strict assumption about the queue: YES asks from takers buying YES, YES bids from takers selling it. Marks each fill to p₁ 10, 60 and 300 seconds later and to Kalshi's result. |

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
./build/kalshi_demo feed-test                                # the private feeds and the restart check, end to end
./build/kalshi_demo group-test                               # order groups and the kill switch, end to end
./build/kalshi_demo demo-tests                               # the order mechanics tests (TRADING-MECHANISM Section 11)
./build/kalshi_demo pause-test                               # cancel-on-pause, at the demo's daily pause
./build/kalshi_demo book-test                                # the engine's own book feed, end to end
./build/kalshi_demo amend-test                               # E9-M's expiry renewal by amend
./build/kalshi_demo result-test                              # the loss stops' inputs against Kalshi's settlement records (no orders)
./build/kalshi_demo cash-test                                # the cash check on shard 2's whole history (no orders)
```

Every order passes the risk checks and is written to the journal before it is sent. A request that gets no reply is looked up, never resent.

`feed-test` runs the restart procedure, then checks that each order's news comes back on the WebSocket: a 1¢ bid seen resting, its cancel seen, a 1-contract take seen as a fill and a position (the cheapest contract offered at 30¢ or less), the journal agreeing with Kalshi, and a restart with an order resting that ends with the order canceled. It prints PASS, FAIL or SKIP for each step (SKIP when the demo book is too thin) and costs at most 30¢ of play money. On Dec 29 all six steps passed, with REST replies in 83–90 ms and each WebSocket update 90–102 ms after sending.

`group-test` makes the event's order group (limit 1 contract), rests a 1¢ bid in it, triggers the group by hand (the bid is canceled and a new order is refused), resets it (orders are accepted again, but the account stays halted), trips it with two 1-contract takes, runs the kill switch with an order resting in a fresh group, and restarts, which deletes the old groups. On Dec 29 every step passed: a trigger canceled the group's order within about 100 ms, Kalshi let the second take fill and tripped the group a few milliseconds later, and the kill switch left nothing resting. The two-take step needs offers on the demo book and is skipped when they move away first, which is common.

`demo-tests` runs the order tests that can run at any time:
- a post-only order that would cross the offer;
- an order that expires after 12 seconds;
- an order whose reply is cut off after 30 ms;
- the same client order ID sent twice;
- a cancel made while the WebSocket is down;
- cancels racing fills (1¢ bids on strikes far above the money, which demo bots sometimes sell into);
- an order sent during a burst that uses up the rate limit;
- a final check that the journal agrees with Kalshi.

Orders that should rest are 1¢ NO bids on a far strike, which nobody fills. On Dec 29 every step passed except the cancel race:
- Kalshi refused the crossing order, and its WebSocket said canceled about 6 ms before the refusal arrived. The order core now accepts that order of events.
- The expiring order was removed within 0.2 s of its expiry second.
- The cut-off order was looked up and found resting about 50 ms later, not resent.
- The duplicate got HTTP 409.
- The missed cancel was recorded by the check under a second after reconnecting.
- The order sent during the burst got a 429 and was journaled as refused.

The cancel race got no fills in 40 daytime tries; the bots only traded at night. `pause-test` checks cancel-on-pause at the demo's daily pause (07:45 to 08:00 New York time): start it within 3 hours before, and keep the computer awake.

`book-test` runs the engine's own book feed (`market_feed`) beside the account:
- the feed starts with about half the markets (all books trusted), then the rest are added;
- the relayed index arrives;
- 25 books are compared with Kalshi's REST copies;
- a 1¢ bid of ours shows on the feed's book, and its cancel takes it off;
- one book message is dropped on purpose: the feed must notice the jump, ask for fresh snapshots and match REST again;
- the connection is dropped: every book must be trusted again;
- a final check (books against REST, no errors, exactly one gap, the account agreeing with Kalshi, nothing resting).

On Dec 29 (17:04 UTC, the 188 strikes of the 18:00 event) every step passed. All books were trusted 1.6 s after starting; the added markets took 0.9 s, and Kalshi's acknowledgment took a sequence number without counting as a gap. The index arrived (the demo relays it too) and 25 of 25 books matched REST. Our bid showed on the book 205 ms after sending (Kalshi's REST reply took 93 ms) and left it 91 ms after the cancel. The dropped message was noticed 1 ms later, at the next one, and every book was trusted again about 130 ms after the snapshot request. After the dropped connection, every book was trusted again in 1.1 s. Orders are 1¢ bids that rest and are canceled.

Kalshi charges a direct member's fee rounded up to $0.0001 on each fill (`money::taker_fee_e4`), not to the cent. The risk limits use the cent-rounded fee (`taker_fee_cents`), which is never smaller.

## Pricing and the model tape

`build/kalshi_engine` runs the pricing each second and writes the tape (plan Decisions 21 and 84), from the model's `forecast.json` and Kalshi's books and relayed index. Live, it takes those from its own WebSocket (`market_feed`) as they arrive; replays read the recorder's files.

```bash
./build/kalshi_engine --feed kalshi --key-dir DIR    # live: ~/engine/data/engine_tape/<date>/engine_tape_<hour>.jsonl.zst
./build/kalshi_engine --feed kalshi --key-dir ~/.kalshi-demo --venue demo --print --seconds 60   # on the demo exchange's data
./build/kalshi_engine --feed recorder                # live from the recorder's files (up to about 5 seconds late)
./build/kalshi_engine --replay 2026-12-28T20:00:00Z --seconds 3600 \
    --data DIR --params-log forecast_log.csv --print     # a recorded hour, as fast as it can, tape on stdout
```

Options: `--key-dir` (the key that signs the feed's connection; required, with no default, since `~/.kalshi` on a laptop may hold a key that can trade), `--venue` (`prod`, the default, or `demo`), `--data` (the recorder's files, default `~/recorder/data/raw`), `--params` (default `~/paper/data/publisher/forecast.json`, reread when it changes), `--params-log` (for replays), `--tape` (default `~/engine/data`).

Each second is priced 150 ms after it, with everything received by then, so the index print stamped at that second is in; an input received in those 150 ms counts as 0 ms old. A replay sees at each second only what the recorder had received by then, so it nearly matches the live tape: the recorder and the engine have separate connections, and the replay leaves out what arrived in the 150 ms.

The tape is about 0.5 MB per hour compressed (about 5 MB as text), around 12 strikes a second.

On the server it runs as `kalshi-engine.service` (`--feed kalshi`, signed with the recorder's read-only key), installed or updated with `deploy/deploy.sh <ip>` (it builds without sanitizers in `build-deploy`, runs the tests, checks that the feed had every book trusted, and checks that the recorder and the publisher kept running). The same script installs `kalshi_live` in `~/engine`, which only the owner runs, by hand ("Real money", below). The tape goes to `~/engine/data/engine_tape`; the recorder's archive job copies finished hours to Azure, and its health check alerts if the engine stops or its tape goes stale. To see it: `journalctl -u kalshi-engine -n 5 -o cat` (one summary a minute).

Two things to know:

- **From the recorder's files, inputs can be about 5 seconds late.** The recorder flushes its files every 5 seconds: on Dec 29 the server's engine saw the index 4 seconds late every minute. Its own feed brings that to 0 (tested on the demo exchange's data). The tape records each input's age.
- **The recorder's book files skip sequence numbers.** Kalshi numbers its acknowledgments in the same sequence as book messages, and the recorder writes those only to `recorder_events`. So when reading files, a jump in the numbers is not a lost message; the engine uses the recorder's own `gap` events instead.

## Shadow quoting (E9-M and E10-M)

`build/kalshi_shadow` is the shadow phase of E9-M and E10-M (plan Section 13): the quoting rules run on each settled hour's recorded data, deciding every 0.2 seconds from what had been received by then. It places nothing. An order goes live L after the decision and stays live L after a cancel is decided, so trades during a cancel's flight still fill it. L is 1 second, a placeholder until cancel latency is measured from the server (Decision 85). Only trades whose taker bought YES can fill a YES ask, and only trades whose taker sold YES a YES bid. Two assumptions bracket the truth:

- **generous:** any such trade at our price, or through it, fills us;
- **strict:** we wait behind everything showing at our price when we joined. A trade through our price fills us under both, since our level was empty then.

With `--out-favorite DIR`, E10-M runs in the same pass, kept off the markets E9-M holds under the same fill model, as it would be live. Its files add two columns E9-M's lack: each order's `side` (`yes` for a YES bid, `no` for a YES ask) and each event's `seconds_in_range`, the seconds some strike's price was in E10-M's range; less `seconds_candidate`, that is how long the p₁ margin alone stopped a quote. E9-M's files keep their columns: on six hours of December 31 the new build wrote E9-M rows identical to the server's.

```bash
./build/kalshi_shadow --settles 2026-12-28T21:00:00Z --hours 5 --data DIR --params-log forecast_log.csv --out DIR
./build/kalshi_shadow --catch-up        # every settled hour not yet in the output, at most 6 days back (the server, hourly)
./build/kalshi_shadow --catch-up --out-favorite DIR    # and E10-M's, into its own files; each hour either lacks
```

It adds rows to `orders.csv`, `trades.csv` and `events.csv` in `--out` (default `~/engine/data/shadow_maker`), and E10-M's to `--out-favorite` (`~/engine/data/shadow_favorite` on the server). An hour takes about 3 seconds on the server; E10-M adds nothing measurable. On the server it runs as `kalshi-shadow.timer`, 7 minutes past each hour, once Kalshi has published the results; the health check alerts if a run fails. To read the results: `deploy/pull_shadow.sh <ip>`, then `Rscript research/maker/shadow_report.R` (E9-M) or `Rscript research/maker/shadow_report.R data/shadow_favorite` (E10-M). The CSV files aren't archived, since they can be rebuilt from the recorded data in Azure.

It is not pass or fail. It tests the code, bounds the fill rate, and shows whether fills come just before p₁ moves against the order, and for E10-M how often the p₁ margin blocks a quote. Each pass rule is judged only on its live run.

## Live quoting (E9-M and E10-M, demo exchange)

`kalshi_engine --quote` runs E9-M with real orders (plan Section 13): the `maker` rule, every 200 ms, on the engine's own pricing and book feed. `--strategies e9m,e10m` runs E10-M beside it (`--strategies e10m` alone, too). On the demo exchange with play money; on the real exchange only with `--venue prod --real-money --key-dir ~/.kalshi-trade`, once the plan's Section 14 prerequisites pass. With `--real-money` the engine first asks Kalshi for the account's keys and stops unless its key has only `read` and `write::trade` ("Real money", below).

```bash
build/kalshi_engine --feed kalshi --venue demo --key-dir ~/.kalshi-demo --params forecast.json \
    --quote --journal ../data/engine/demo_quote_journal.jsonl --releases ../research/calendar/releases.csv
```

- At start it runs the kill switch, deletes old order groups and checks the journal against Kalshi (`account`). The account must be the engine's alone: an order placed by hand, or by `kalshi_demo`, makes the account unfit to trade until the engine restarts.
- **Sizing from the balance** (plan Decision 95). At a test's first start, once the account is ready, the engine takes its balance (cash on shard 2 plus what open orders put at risk) as the basis and writes it to the journal; every later start reads it back, so the size and stops stay the same for the whole test. A new test (a new journal) reads the balance again. Everything is a share of it: 4% at risk on one event, 8% at once, the daily pause at 12%, the total stop at 40%, the bad-day halt at 100%, and each order's contracts are as many as 4% buys at its price. The start logs them, for example `sizing from $26.28 (...): at most $1.05 at risk on one event and $2.10 at once; the daily pause at $3.15, the total stop at $10.51, the bad-day halt at $26.28; order groups of 1 contract`.
- **Two strategies** (plan Decision 94). Each has its own orders (`e9m-` and `e10m-` client IDs), its own request in flight, its own loss stops counting only its own results, and its own lines in the log (the quote log's `cid` column; stop and result lines carry the strategy's prefix there). E10-M never quotes a strike on which E9-M has an order live, filled or being placed in the event, and cancels its own there if E9-M takes it. The risk gate holds each strategy to 4% of the basis on one event and the account to 8% while both run ($1 and $2 at $25); 8% at once is unchanged. An event's order group allows what both strategies' orders could take. One strategy's total stop cancels its orders and stops it for good; once every strategy running is at its total stop, the kill switch halts the account.
- Each order is post-only, `good_till_canceled` with `expiration_time` 60 seconds ahead (never past the rule's cutoff: 10 minutes before settlement for E9-M, 30 for E10-M), `cancel_order_on_pause`, `self_trade_prevention_type` `taker_at_cross`, in its event's order group (limit: the most one order could take), and through the risk gate first.
- It cancels when the rule does (p₁ within m/2, outbid, stale data, cutoff), when the account isn't ready, the feed is disconnected or no book message has come for 60 seconds, the exchange status says trading isn't active (or is a minute and a half old), within a minute of a scheduled pause (Thursday 3–5 a.m. ET; the demo's daily 07:45–08:00 too), or in an hour with a release. Nothing new goes up while an order is sent, unanswered or being canceled, since it might have filled. A cancel Kalshi hasn't confirmed in 5 seconds is sent again.
- What is left of a partly filled order keeps resting under the same cancel rules; once the order ends, the event takes no more. After an order ends unfilled the next waits 2 seconds; an event takes at most 40.
- The quote log (`--quote-log`, default `quote_log.csv` beside the journal) has one line per action (place, cancel, renew) with what the rule saw, and one per change (resting, canceled, rejected, filled), plus marks of p₁ 10, 60 and 300 seconds after each fill for the markouts. `price` is the order's YES price and `side` what it buys (`no` for a YES ask, `yes` for a YES bid). Lines are written as things finish; sort by `ms`. A log written by an older engine, with other columns, is refused: give a new file.
- **Loss stops** (plan Decisions 80, 93 and 95; the amounts here are at $25, as shares of the basis they are 12% and 40%). Once an event our orders filled on settles, the engine reads each filled market's result (`GET /markets/{ticker}`, counted once it is determined) and writes the event's realized result to the journal: $1 a contract on the side that won, less the price and fees. If the results of the events settling on one New York day reach −$3, it cancels and quotes nothing until midnight New York time, then goes on by itself. If all results reach −$10, the strategy cancels and stops, and the journal keeps the stop in force after a restart, so only the owner can start a new test (with a new journal); with E9-M alone that runs the kill switch, which halts the account. A filled event whose result is still unknown 30 minutes after its close also stops quotes, since the stops can't be checked without it. Each change is logged and written to the quote log (`result`, `pause`, `stop`, `wait`, `resume`).
- **Cash check** (plan Section 12, "Unattended trading"). At start, and then about once an hour whenever nothing rests (E9-M has nothing on the book from 10 minutes before each settlement), the account reads shard 2's cash to the micro-dollar and checks that Kalshi's fills, settlements and shard transfers since the last reading explain it, to $0.0001, and that each event's result in the journal (every strategy's together) matches Kalshi's settlement. Each reading that checks out goes in the journal, so the next check starts there, across restarts too. A difference is checked again 2 minutes later; if it's still there, the account stops trading until the engine restarts, and the start checks again from the same reading. After looking into a difference (a transfer made by hand, say), start once with `--accept-cash` to take the cash as it is.
- Stopping (Ctrl-C, or `--seconds`) waits for the request in flight, then runs the kill switch.

`kalshi_demo amend-test` checks the renewal on its own: a 1¢ bid that won't fill, its expiry pushed out 2 minutes by an amend (same order ID, still resting past its first expiry), the same amend again refused as changing nothing, then canceled. Run it while the engine isn't quoting on the same account.

**First demo run (December 30, 15:37–16:01 UTC; the laptop then slept until 17:36).**
- **Orders:** 17 orders placed, at 9–20¢, all accepted in 81–104 ms.
- **Cancels:** all 17 canceled by the rule, 11 outbid and 6 for margin. Kalshi confirmed each in 78–93 ms, after 0.4 to 10.8 seconds of resting (median 3.4).
- **Not seen:** no fills, and no renewals (no order rested the 30 seconds a renewal needs).
- **Account:** the journal agreed with Kalshi at every minute check, and the account WebSocket, closed by Kalshi at 15:55, was back in 1 second.
- **Feed:** the 60-second book-age rule stopped quotes when the demo's books went quiet before settlement.
- **Stop:** on waking, `--seconds` had passed, and the kill switch left nothing resting.
- **`amend-test`:** passed all 7 steps the same afternoon. Kalshi's read host lagged its trading host by about 0.4 seconds: an order just placed wasn't found yet, and an amended one still showed its old expiry, so the test waits for both.

**Second demo run (December 30, 17:46–19:46 UTC, three events).**
- **Orders:** 33 orders, all accepted (80–114 ms, except one slow reply of 1.7 s).
- **Renewals:** 67 expiry renewals, every one accepted in 77–119 ms. The longest order rested 12 minutes.
- **One fill,** at a YES price of 11¢. The event took no more orders after it, Kalshi's position (−1 YES) and cash (−89¢) matched the journal, and the marks came in at 10, 60 and 300 seconds: p₁ 10.8%, 6.2% and 1.3%. It settled NO, +11¢.
- **Cancels:** 31 by the quoter — 13 outbid, 10 margin, 7 while the account or feed was reconnecting, 1 for stale books. The last order was canceled by the kill switch at the stop.
- **Connections:** Kalshi's demo closed the WebSockets about 15 times in two hours; each reconnect took about a second. The journal agreed with Kalshi at all 120 checks.

**Loss stops and the cash check on the demo exchange (December 30–31), each run on a copy of the demo journal so the real one stays a true record.**
- **`result-test`:** for all 15 settled markets on the demo account, the result `GET /markets` gives matched Kalshi's settlement, revenue was $1 a winning contract, and `event_result` made what Kalshi's settlement made, fees and a 0.81-contract fill included. E9-M's fill from the second run: +$0.11 both ways.
- **A result looked up live:** with the journal line that had forgotten that fill's event removed, the engine at start blocked quotes ("result … still unknown 550 minutes after its close"), looked the result up within a second (+$0.11), wrote it to the journal, cleared, quoted (one order at 4¢), and forgot the event at the next minute's check.
- **Total stop:** a made-up −$10.00 result from the day before stopped quoting at start and ran the kill switch; no order was placed.
- **Daily pause across midnight:** a made-up −$3.00 result from 10 p.m. paused quoting from 11:59 p.m., and at exactly midnight New York time the log said "loss stops clear: today $0.00, in total −$3.00" and quoting resumed (no strike qualified in the next three minutes). The laptop then slept; on waking the stop's final check couldn't reach Kalshi, but nothing had been placed, and none rested.
- **`cash-test`:** from $0 before anything reached shard 2, Kalshi's records (a $25.00 transfer, 18 fills for −$1.7186, 15 settlements for +$3.00) explain the $26.2814 there exactly; starting from a made-up reading in the middle works too, and a cent too much is caught.
- **Cash check in the engine:** started from $0, the start check explained the whole history and the account was ready; started from a reading $1 off, it found "−$1.0000 unexplained" and the account stayed not ready; restarted with `--accept-cash`, it took the cash as it was and was ready.

**E9-M and E10-M together (January 1, 21:30–22:35 UTC, `--strategies e9m,e10m`, on a copy of the demo journal with its $26.28 basis).**
- **Start:** "at most $1.05 at risk on one event for each strategy, $2.10 for the account, and $2.10 at once; each strategy's daily pause at $3.15 and total stop at $10.51 of its own results; … order groups of 2 contracts". An old quote log, with the columns before `side`, was refused at start as intended.
- **E9-M:** two fills, one in each event: a 6¢ YES ask filled 2 seconds after it was placed, and a 4¢ one after 1 minute 50 seconds and three expiry renewals (86–101 ms). The first event's result was looked up and recorded as E9-M's, +$0.06, and the cash check explained every change ($26.28 → $25.34 → $25.38).
- **E10-M:** held off while the first event was inside its 30-minute cutoff, then found no strike to quote in its window (22:00–22:30): the demo's books, which don't follow the real BTC price, never offered a favorite at 66–90¢ a margin away from p₁. Its YES bids are exercised in the shadow replay instead, and a resting YES bid through the API in `amend-test`.
- **Stop:** the kill switch left nothing resting and triggered the event's order group, as it does every group.

Not applied yet, as in `maker`: E1's index-move threshold and maximum quote age (Decision 82). L, the cancel latency in the margin, is still the 1-second placeholder. It was first measured in production on January 2 (18 ms at the 95th percentile in a quiet hour, "Real money" below), and changes only when E9-M's values are frozen, after a run in a busy hour.

## Real money: the trading key and `kalshi_live`

`build/kalshi_live` holds the few commands that may touch the real exchange. On the server it signs with the engine's own trading key in `~/.kalshi-trade/` (`key_id`, `private_key.pem`), a key that can place and cancel orders but can't move money or make keys, and that can be revoked at any time (plan Decision 88). `--venue demo` runs the same commands on the demo exchange with play money, as a rehearsal. On production every command that writes needs `--real-money`; the rest get a read-only address.

```bash
kalshi_live check-key                  # the key's permissions as Kalshi lists them, and whether it may trade; cash; resting orders
kalshi_live balance                    # cash, in total and on each shard
kalshi_live orders                     # resting orders at Kalshi
kalshi_live --real-money latency-probe # the cancel-latency probe, 300 cycles (about 10 minutes); latency-probe 100 for fewer
kalshi_live --real-money cancel-all    # the kill switch
```

**Making the trading key.** Kalshi's website may not offer a choice of permissions, but its API does: a key with full access can register a public key as a new key with only `read` and `write::trade`. So the key pair is made on the server, and only its public half leaves it:

1. On the server:
   ```bash
   mkdir -m 700 ~/.kalshi-trade
   openssl genpkey -algorithm ed25519 -out ~/.kalshi-trade/private_key.pem && chmod 600 ~/.kalshi-trade/private_key.pem
   openssl pkey -in ~/.kalshi-trade/private_key.pem -pubout -out ~/.kalshi-trade/public_key.pem
   ```
2. On the laptop, fetch the public half and register it with the laptop's full-access key (`check-key` shows a key's permissions first):
   ```bash
   scp -i ~/.ssh/kalshi-recorder.pem azureuser@<server>:.kalshi-trade/public_key.pem /tmp/engine_public_key.pem
   engine/build/kalshi_live --key-dir ~/.kalshi check-key
   engine/build/kalshi_live --key-dir ~/.kalshi --real-money make-trading-key /tmp/engine_public_key.pem engine-server
   ```
   It prints the new key's ID. A file holding a private key is refused before anything is sent.
3. On the server, save the ID and check: `echo <ID> > ~/.kalshi-trade/key_id && chmod 600 ~/.kalshi-trade/key_id`, then `~/engine/kalshi_live check-key` should say "It may trade for the engine".
4. Cash: API orders spend only the cash on KXBTCD's shard 2, and the trading key can't move money, so after depositing, move it from the laptop: `engine/build/kalshi_live --key-dir ~/.kalshi --real-money fund-shard 25`.

To revoke the key: `engine/build/kalshi_live --key-dir ~/.kalshi --real-money revoke-key <ID>` on the laptop, or delete `~/.kalshi-trade` on the server.

**Made January 1–2, 2027.** The key pair was made on the server, and its public half was registered from the laptop as "engine-server" with only `read` and `write::trade`; `check-key` on the server says it may trade. $25.00 was moved to shard 2 (the rest of the account stays on shards 0 and 3, where API orders on KXBTCD can't spend it). The account's keys are now: the laptop's ("btc-pred-trading", full access, never loaded by the engine), the recorder's on the server in `~/.kalshi` ("btc-pred-trading-azure", `read` only, as `check-key` shows), and the engine's.

**The cancel-latency probe** (plan Decision 85). From the server, each cycle rests one 1¢ YES bid and cancels it 0.3–0.7 seconds later; every 10th cycle triggers the probe's order group instead (which cancels the bid) and resets it. A cycle starts every 2 seconds.
- **What it times:** for each request, from sending it to Kalshi's reply, and to the private WebSocket's report (the order resting, or canceled). The cancel's report is when the engine knows a quote is gone.
- **Safety:**
  - The bid rests where the best YES bid is 30¢ or more, on the next event with 15 minutes left. It sits 29 ticks or more behind the best bid and never crosses; it fills only if someone sells YES at 1¢ that others pay 30¢ or more for, and then can lose at most 1¢.
  - Each order is post-only, 1 contract, expires within a minute, and rests in an order group with a limit of 1 contract. It goes through the risk gate and the journal first.
  - The probe stops after 3 fills or 5 failed requests in a row. Ctrl-C stops it after the cycle, and it cancels what it placed.
  - Orders that aren't the probe's are left alone: no kill switch, and no old order groups deleted. Run it while the engine isn't quoting on the account, since the engine would take the probe's orders for someone else's and stop quoting until it restarts.
- **Budget:** a cycle costs 12 of Kalshi's rate-limit tokens (an order 10, a cancel 2), about 6 a second against Basic's 100.
- **Output:** a table of the median, 95th percentile and largest of each, plus the number of replies that needed a new connection. Every request also goes to `~/engine/data/live/latency_<time>.csv`; `probe.hpp` describes the columns. Its journal is `~/engine/data/live/journal.jsonl`.

**First production run (January 2, 03:17–03:27 UTC, 10:17 p.m. in New York, from the server).** 300 cycles signed with the server's trading key ("engine-server", `read` and `write::trade` only). The bids were on KXBTCD-27JAN0123-T41099.99, whose best YES bid was 99¢. All 630 requests succeeded, there were no fills, and shard 2 held $25.00 before and after, with nothing left resting.

| Milliseconds | n | median | 95th percentile | largest |
|---|---|---|---|---|
| create, reply | 300 | 14.7 | 18.2 | 28.9 |
| create, private feed's report | 300 | 14.9 | 20.8 | 47.8 |
| cancel, reply | 270 | 14.5 | 17.9 | 22.4 |
| cancel, private feed's report | 270 | 14.8 | 18.3 | 60.9 |
| group trigger, reply | 30 | 14.6 | 16.9 | 18.6 |
| group trigger, private feed's report | 30 | 14.8 | 18.2 | 18.6 |
| group reset, reply | 30 | 9.7 | 10.3 | 10.9 |

Every reply came on a kept-alive connection. The slowest cancel report (60.9 ms) followed a reply in 9.8 ms: the feed was late, not the cancel. The copy is in `data/engine/live_prod/`. This was a quiet hour; a busy one should be measured too before L in the margin (`maker`, 1 second until now) is set from it.

**Rehearsal on the demo exchange (January 1, from the laptop).**
- **The demo key, 26 cycles (23:29–23:31 UTC).** Creates took a median of 92.6 ms (95th percentile 97.8 ms), cancels 94.7 (99.1), group triggers 84.2 (94.5, 2 of them) and resets 84.3. The private feed's report came within about a millisecond of each reply. On the demo's thin book (a single strike with a bid, of 5–10¢) demo bots sold YES at 1¢ into three of the bids. The probe stopped at 3 fills as designed, and cash fell by exactly the 3¢ ($26.38 → $26.35). The three cancels Kalshi answered 404 were for orders that had already filled. Nothing was left resting.
- **A key with only `read` and `write::trade`.** It was made from a public key with `make-trading-key` (a private key file was refused). `check-key` showed those two permissions and said the key may trade. Kalshi refused its shard transfer (403 `insufficient_scope:_write::transfer_required`) and a key made with it (403 `insufficient_scope:_write_required`).
- **The probe signed with that key, 20 cycles (23:37–23:38 UTC).** No failures and no fills, so those two permissions cover everything the probe and the engine do: orders, cancels, order groups (made, triggered, reset, deleted), the private WebSocket channels, cash and positions. Creates took a median of 92.1 ms (99.2 ms at the 95th percentile) and cancels 86.5 (105.9).
- **Revoked** with `revoke-key`. The deleted key then got HTTP 401 on its next request.

## Still to build

The cancel-latency probe in a busy hour, to go with the quiet one above. Also a live crossing in the cancel race, and cancel-on-pause (`pause-test`: the demo announced its pause on December 30 but never paused).
