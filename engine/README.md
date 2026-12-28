# Order engine

Will place and track orders on Kalshi, first on the demo exchange and later with real money. Only the demo exchange's address is in the code, so nothing here can trade real money.

## Build and test

Needs `cmake libboost-dev libssl-dev libsimdjson-dev`, the same as the recorder.

```bash
cmake -S . -B build && cmake --build build
./build/engine_tests ../research/calendar/releases.csv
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

## Still to build

The private WebSocket feeds for fills and order updates, matching our records against Kalshi's at start-up, order groups, the main loop, and the rest of the demo tests in `docs/TRADING-MECHANISM.md` Section 11.
