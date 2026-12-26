# Market data recorder

Records every KXBTCD market on Kalshi, the BTC index Kalshi relays, and BTC trades and quotes from Coinbase and Kraken. It only reads data; it contains no order code.

## Build and run

Needs `cmake ninja-build libboost-dev libssl-dev libsimdjson-dev libzstd-dev`, and a Kalshi key in `~/.kalshi/key_id` and `~/.kalshi/private_key.pem`.

```bash
cmake -S . -B build -G Ninja && cmake --build build
./build/recorder --data-dir ../data/raw          # Ctrl+C stops it cleanly
./build/verify ../data/raw                       # checks what was recorded
./build/verify --cat FILE.jsonl.zst | head       # prints a file
```

`deploy/deploy.sh <ip>` installs it on the server as a service. `deploy/pull.sh <ip>` copies finished files to this computer.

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
| `kraken_bbo`, `kraken_trade` | BTC/USD best bid and ask, and trades |
| `recorder_events` | Connects, disconnects, gaps, clock status, disk space, REST round-trip times |

A name ending in `.part` is still being written. `.crashed` marks a file cut off by a crash; it is readable up to its last flush, at most a few seconds earlier.

## Rebuilding books

- **Kalshi:** a snapshot replaces the book. Add each later change on the same connection, skipping any whose `clock` is at or below the snapshot's. Several changes can share one `clock`. Fresh snapshots arrive just after each hour, on every reconnect, and after any gap.
- **Coinbase:** a snapshot arrives only on connecting, so start from the latest one, which may be in an earlier file.
- Discard books when `c` changes, and wait for the new snapshot.
