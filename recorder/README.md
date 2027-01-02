# Market data recorder

Records every KXBTCD market on Kalshi, the BTC index Kalshi relays, and BTC/USD trades and quotes from all seven exchanges behind that index. It only reads data; it contains no order code.

## Build and run

Needs `cmake ninja-build libboost-dev libssl-dev libsimdjson-dev libzstd-dev`, and a Kalshi key in `~/.kalshi/key_id` and `~/.kalshi/private_key.pem`. On the server that key has only Kalshi's `read` permission (the engine's `kalshi_live check-key` shows a key's permissions), so it can't trade.

```bash
cmake -S . -B build -G Ninja && cmake --build build
./build/recorder --data-dir ../data/raw          # Ctrl+C stops it cleanly
./build/verify ../data/raw                       # checks what was recorded
./build/verify --cat FILE.jsonl.zst | head       # prints a file
```

`deploy/deploy.sh <ip>` installs it on the server as a service. `deploy/pull.sh <ip>` copies finished files to this computer.

## Alerts and archiving

Two scheduled jobs run beside the recorder on the server:

- **Health check**, every 2 minutes: recorder running, every feed fresh, clock synced, disk space left, and, once they are installed, the engine running and writing its tape and the last shadow-quoting run having worked. It checks in with healthchecks.io, which messages you if a check fails twice in a row or the check-ins stop.
- **Archive**, hourly: copies finished files to Azure Blob Storage, then deletes local copies older than 7 days, but only after confirming that Azure's copy has the same size and checksum. The engine's model tape (`~/engine/data/engine_tape`) goes the same way, to `engine_tape/` in the same container. It is kept outside the recorder's folder because the recorder marks every unfinished file in its folder as crashed when it starts.

Copy `deploy/ops/ops.env.example` to `deploy/ops.env`, fill it in, then run `deploy/deploy_ops.sh <ip>`. To look at recent results on the server: `journalctl -u kalshi-health -u kalshi-archive -n 20 -o cat`.

`pull.sh` only sees the last 7 days. Older files are in the storage account, under the same paths.

## Data format

Files are `<stream>/<UTC date>/<stream>_<start time>.jsonl.zst`, one per stream per hour. Each line is

```
{"r": receive time (ns, UTC), "c": connection number, "d": the message exactly as received}
```

| Stream | Contents |
|---|---|
| `kalshi_book` | Order book snapshots and changes |
| `kalshi_trade`, `kalshi_ticker`, `kalshi_lifecycle` | Trades, tickers, market openings and settlements |
| `kalshi_index`, `kalshi_index_5hz` | BRTI, about once and up to five times per second |
| `kalshi_market_list` | Strikes, rules, and open and close times |
| `kalshi_rest_book` | Sampled REST books, used by `verify` |
| `coinbase_book`, `coinbase_trade` | BTC-USD book (batched by Coinbase) and trades |
| `kraken_bbo`, `kraken_trade` | Best bid and ask, and trades |
| `bitstamp_book`, `bitstamp_trade` | Top 100 levels about 10 times per second, and trades |
| `gemini_bbo`, `gemini_trade` | Best bid and ask, and trades |
| `cryptocom_book`, `cryptocom_trade` | Top 10 levels, and trades |
| `bullish_bbo`, `bullish_trade` | Best bid and ask, and trades |
| `lmax_book`, `lmax_ticker` | Book once per second, and last trade with best bid and ask |
| `*_other` | Subscription replies and anything unrecognized |
| `recorder_events` | Connects, disconnects, gaps, clock status, disk space, REST round-trip times |

A name ending in `.part` is still being written. `.crashed` marks a file cut off by a crash; it is readable up to its last flush, at most a few seconds earlier.

Lost messages are detected for Kalshi (sequence numbers) and for Coinbase and Kraken trades (consecutive trade IDs). The other feeds have no usable counter, so only disconnects are logged.

Several feeds start with a batch of recent trades on connecting (Bullish, Crypto.com, Coinbase's `last_match`). Remove duplicates by trade ID.

## Rebuilding books

- **Kalshi:** a snapshot replaces the book. Add each later change on the same connection, skipping any whose `clock` is at or below the snapshot's. Several changes can share one `clock`. Fresh snapshots arrive just after each hour, on every reconnect, and after any gap.
- **Bitstamp, Crypto.com, LMAX:** every message is a complete view of the levels listed above.
- **Coinbase:** a snapshot arrives only on connecting, so start from the latest one, which may be in an earlier file.
- Discard books when `c` changes, and wait for the new snapshot.
