# Order engine

Will place and track orders on Kalshi, first on the demo exchange and later with real money. Only the demo exchange can take orders: the real exchange's address is in the code for market data alone, and `rest` refuses anything but GET there, so nothing here can trade real money.

It also prices every strike of the next settlement once a second from the model, and writes what it saw and computed to the model tape (`kalshi_engine`, below). That part reads market data and sends no orders. With `--quote` it also runs E9-M with real orders, on the demo exchange only ("Live quoting", below).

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
| `risk` | Checks every order before it goes out: one contract at most, at most $1 at risk on one event, $2 across all events, enough cash, a taking order no larger than a quarter of the size shown in the book, and a halt after losing $25 in a New York day (counted from each event's result, which `quote_loop` gives it). |
| `tokens` | Kalshi's rate limit (orders cost 10 tokens, cancels 2). Keeps a reserve so cancels still go through when orders have used up the budget. |
| `kalshi_json` | Builds order requests and reads Kalshi's replies, order updates and fills. Says what a reply means: accepted, rejected, unknown (look it up, don't resend), rate-limited or paused. |
| `ledger` | Writes every step to a journal on disk before acting on it, and rebuilds the orders from it after a restart. A line cut short by a crash is skipped; it was never acted on. It also keeps each settled event's realized result, and, while quoting, holds an event our orders filled on until its result is recorded. |
| `account_state` | Applies the private WebSocket channels (`fill`, `user_orders`, `market_positions`, `order_group_updates`) to the journal, a table of positions and the engine's order groups, and compares the journal with Kalshi's records: positions per market, and fills that add up to what each order reports. Notes orders and fills that aren't the engine's, and keeps every order group trigger. No network, so it is tested offline. |
| `signer` | Signs each request with the API key (Ed25519 or RSA), as the recorder does. Refuses a private key that other users on the computer can read. |
| `rest` | HTTPS requests to Kalshi over kept-alive connections. Reads go to Kalshi's separate read host, everything else to the main one. A read that fails or is rate-limited is tried again; an order request never is, since its outcome must be looked up. Two addresses: the demo exchange, and the real exchange's market data, which is read-only (anything but GET throws before sending). |
| `sync` | Brings the journal up to date from Kalshi's REST records (orders, fills, positions, cash), cancels one order (naming its market, so Kalshi sends the cancel to the right exchange shard), makes, triggers, resets and deletes order groups (naming their shard), and the kill switch: Cancel All, trigger every order group, then check and cancel what's left. |
| `ws` | One signed WebSocket connection to Kalshi that reconnects by itself (with growing pauses) and drops a connection that goes quiet for 30 seconds. |
| `account` | The engine's live view of its account: the restart procedure (kill switch, delete old order groups, connect, subscribe, then rebuild from REST and compare with the journal), the same check after every reconnect and every minute, one order group per event with a limit of 1 contract (deleted once the event settles), the kill switch while running, and `ready()`, the gate for new orders. A triggered group or the kill switch halts the account until a person restarts the engine. While quoting it also runs the cash check (`reconcile`) at start and about hourly while nothing rests; a difference seen twice stops trading until a restart. |
| `reconcile` | The cash check, with no network: between two readings of shard 2's cash, every change must be one of Kalshi's own fills (the price of the side given plus the fee), settlements ($1 a contract that won) or shard transfers, to $0.0001; and each event's result in the journal must match Kalshi's settlement. Tested offline and on the demo account's whole history. |
| `kalshi_book` | Rebuilds Kalshi's order book for each strike from the recorded snapshots and changes, and keeps the list of strikes for each hour. A book stops being trusted after a lost message or an impossible change, until the next snapshot. |
| `market_feed_state` | The engine's own feed of Kalshi's books and the relayed index, without the network: subscribes to the wanted markets' books and to the index, adds new markets once Kalshi has acknowledged the subscription, counts sequence numbers on every message (acknowledgments take numbers too), and after a jump in the book subscription distrusts every book and asks for fresh snapshots (at most one request every 5 seconds). A book still untrusted 5 seconds after it was asked for is asked for again. Markets closed over an hour ago are forgotten, so a process running for weeks doesn't grow. Tested offline. |
| `market_feed` | Runs `market_feed_state` on a WebSocket of its own: the market list from REST every minute and each second from 1 to 5 seconds after each hour (then at 10), since an hourly event's markets open on the hour (the new event was listed 3 seconds after on Dec 29) (KXBTCD markets settling within 2 hours), a reconnect after any error from Kalshi, and `check_book`, which compares one book with Kalshi's REST copy as the recorder does. Used by `kalshi_engine --feed kalshi`. |
| `pricer` | Each second, p₁ for every strike of the event settling next: the chance the settlement average ends above it, from the model's forecast and the relayed index alone, never Kalshi's prices. Uses the same formula as the dashboard publisher (whose `tail`, `market` and `forecast` files it builds on). Says why it can't price (no index, a stale forecast, no strikes) and when it shouldn't trade (final minute, release hour). |
| `tape` | Writes one line per second to the model tape: the inputs, their ages, the forecast used, and p₁ beside Kalshi's bid and ask for each strike that matters. Same file format as the recorder: one zstd file per UTC hour, `.part` while open. |
| `params_log` | Reads `forecast_log.csv`, so a replay uses the forecast that was current at each moment. |
| `feeds` | Reads the recorder's streams that pricing needs (index, market list, books, lost-message reports) up to a given moment. Shared by `kalshi_engine` and `kalshi_shadow`. |
| `maker` | E9-M's quoting rule: which strike to rest one YES ask on (above the expected settlement, 3–20¢, at least p₁ + m, join only), the margin m = max(1¢, 2·Δ·σ$·√(L + D)), and when to cancel (data, the 10-minute cutoff, p₁ within m/2, outbid). It only decides; the live engine will reuse it. |
| `quoter` | E9-M's order decisions from the pricing snapshot and the journal, with no network: rest one YES ask per event (a NO bid), wait on an order that is sent, unanswered or being canceled, cancel when the rule, the schedule, a pause, the feed or the account says so, renew the 60-second expiry 30 seconds before it lapses (never past the 10-minute cutoff), and no more orders in an event after a fill. Also the quote log's lines, with marks 10, 60 and 300 seconds after each fill. Tested offline. |
| `stops` | E9-M's loss stops, with no network (plan Decisions 80 and 93): each event's realized result from its fills and its markets' results; a pause until New York midnight once a New York day's results reach −$3; the total stop at −$10; and no quotes while a filled event's result is still unknown 30 minutes after its close. Tested offline. |
| `quote_loop` | Sends what `quoter` decides, one request at a time: the risk gate, the journal, the event's order group from `account`, then the order; an unclear answer is looked up, never resent. Renews with an expiry-only amend, which keeps the order's place in the queue. Reads Kalshi's exchange status every 30 seconds, and runs the kill switch when the engine stops. Every 20 seconds it looks up the result of each settled event our orders filled on and records it; each tick it checks the loss stops, and runs the kill switch at the total stop. |
| `shadow` | Runs the rule on recorded data with no orders and fills the hypothetical orders from the trades that followed, under a generous and a strict assumption about the queue. Marks each fill to p₁ 10, 60 and 300 seconds later and to Kalshi's result. |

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

On the server it runs as `kalshi-engine.service` (`--feed kalshi`, signed with the recorder's read-only key), installed or updated with `deploy/deploy.sh <ip>` (it builds without sanitizers in `build-deploy`, runs the tests, checks that the feed had every book trusted, and checks that the recorder and the publisher kept running). The tape goes to `~/engine/data/engine_tape`; the recorder's archive job copies finished hours to Azure, and its health check alerts if the engine stops or its tape goes stale. To see it: `journalctl -u kalshi-engine -n 5 -o cat` (one summary a minute).

Two things to know:

- **From the recorder's files, inputs can be about 5 seconds late.** The recorder flushes its files every 5 seconds: on Dec 29 the server's engine saw the index 4 seconds late every minute. Its own feed brings that to 0 (tested on the demo exchange's data). The tape records each input's age.
- **The recorder's book files skip sequence numbers.** Kalshi numbers its acknowledgments in the same sequence as book messages, and the recorder writes those only to `recorder_events`. So when reading files, a jump in the numbers is not a lost message; the engine uses the recorder's own `gap` events instead.

## Shadow quoting (E9-M)

`build/kalshi_shadow` is E9-M's shadow phase (plan Section 13): the quoting rule run on each settled hour's recorded data, deciding every 0.2 seconds from what had been received by then. It places nothing. An order goes live L after the decision and stays live L after a cancel is decided, so trades during a cancel's flight still fill it. L is 1 second, a placeholder until cancel latency is measured from the server (Decision 85). Only trades whose taker bought YES can fill it, and two assumptions bracket the truth:

- **generous:** any such trade at or above our price fills us;
- **strict:** we wait behind everything offered at our price when we joined. A trade above our price fills us under both, since our level was empty then.

```bash
./build/kalshi_shadow --settles 2026-12-28T21:00:00Z --hours 5 --data DIR --params-log forecast_log.csv --out DIR
./build/kalshi_shadow --catch-up        # every settled hour not yet in the output, at most 6 days back (the server, hourly)
```

It adds rows to `orders.csv`, `trades.csv` and `events.csv` in `--out` (default `~/engine/data/shadow_maker`). An hour takes about 2 seconds. On the server it runs as `kalshi-shadow.timer`, 7 minutes past each hour, once Kalshi has published the results; the health check alerts if a run fails. To read the results: `deploy/pull_shadow.sh <ip>`, then `Rscript research/maker/shadow_report.R`. The CSV files aren't archived, since they can be rebuilt from the recorded data in Azure.

It is not pass or fail. It tests the code, bounds the fill rate, and shows whether fills come just before p₁ moves against the order. E9-M's pass rule is judged only on the live run.

## Live quoting (E9-M, demo exchange)

`kalshi_engine --quote` runs E9-M with real orders (plan Section 13): the `maker` rule, every 200 ms, on the engine's own pricing and book feed. Only on the demo exchange, with play money: the real exchange's address is read-only, and trading there needs its own key and venue (Plan Phase 4, Decision 88).

```bash
build/kalshi_engine --feed kalshi --venue demo --key-dir ~/.kalshi-demo --params forecast.json \
    --quote --journal ../data/engine/demo_quote_journal.jsonl --releases ../research/calendar/releases.csv
```

- At start it runs the kill switch, deletes old order groups and checks the journal against Kalshi (`account`). The account must be the engine's alone: an order placed by hand, or by `kalshi_demo`, makes the account unfit to trade until the engine restarts.
- Each order is one contract, post-only, `good_till_canceled` with `expiration_time` 60 seconds ahead (never past the 10-minute cutoff), `cancel_order_on_pause`, `self_trade_prevention_type` `taker_at_cross`, in its event's order group (limit 1 contract), and through the risk gate first.
- It cancels when the rule does (p₁ within m/2, outbid, stale data, cutoff), when the account isn't ready, the feed is disconnected or no book message has come for 60 seconds, the exchange status says trading isn't active (or is a minute and a half old), within a minute of a scheduled pause (Thursday 3–5 a.m. ET; the demo's daily 07:45–08:00 too), or in an hour with a release. Nothing new goes up while an order is sent, unanswered or being canceled, since it might have filled. A cancel Kalshi hasn't confirmed in 5 seconds is sent again.
- After a fill the event takes no more orders. After an order ends unfilled the next waits 2 seconds; an event takes at most 40.
- The quote log (`--quote-log`, default `quote_log.csv` beside the journal) has one line per action (place, cancel, renew) with what the rule saw, and one per change (resting, canceled, rejected, filled), plus marks of p₁ 10, 60 and 300 seconds after each fill for the markouts. Lines are written as things finish; sort by `ms`.
- **Loss stops** (plan Decisions 80 and 93). Once an event our orders filled on settles, the engine reads each filled market's result (`GET /markets/{ticker}`, counted once it is determined) and writes the event's realized result to the journal: $1 a contract on the side that won, less the price and fees. If the results of the events settling on one New York day reach −$3, it cancels and quotes nothing until midnight New York time, then goes on by itself. If all results reach −$10, it runs the kill switch: the account halts, and the journal keeps the stop in force after a restart, so only the owner can start a new test (with a new journal). A filled event whose result is still unknown 30 minutes after its close also stops quotes, since the stops can't be checked without it. Each change is logged and written to the quote log (`result`, `pause`, `stop`, `wait`, `resume`).
- **Cash check** (plan Section 12, "Unattended trading"). At start, and then about once an hour whenever nothing rests (E9-M has nothing on the book from 10 minutes before each settlement), the account reads shard 2's cash to the micro-dollar and checks that Kalshi's fills, settlements and shard transfers since the last reading explain it, to $0.0001, and that each event's result in the journal matches Kalshi's settlement. Each reading that checks out goes in the journal, so the next check starts there, across restarts too. A difference is checked again 2 minutes later; if it's still there, the account stops trading until the engine restarts, and the start checks again from the same reading. After looking into a difference (a transfer made by hand, say), start once with `--accept-cash` to take the cash as it is.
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

Not applied yet, as in `maker`: E1's index-move threshold and maximum quote age (Decision 82). L, the cancel latency in the margin, is still the 1-second placeholder until it is measured in production.

## Still to build

Cancel-latency measurements from the server with its own trading key (Decision 88), a live crossing in the cancel race, and cancel-on-pause (`pause-test`: the demo announced its pause on December 30 but never paused).
