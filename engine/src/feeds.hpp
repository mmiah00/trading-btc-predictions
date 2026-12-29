#pragma once
// The recorder's streams that pricing needs, read in receive order up to a moment: the relayed index (5 Hz and each
// second), the market list, the order books, and the recorder's reports of lost book messages. Live, catch_up gets
// what the recorder has flushed so far (it flushes every 5 seconds); in a replay, exactly what had been received by
// then. Shared by kalshi_engine and kalshi_shadow.
#include "kalshi_book.hpp"
#include "market.hpp"
#include "tail.hpp"
#include <string>

class RecorderFeeds {
public:
    explicit RecorderFeeds(const std::string& data_dir);

    // Reads enough to know the state at `now_ms`: the index of the last two minutes, the market list of the last 30
    // (a full one is saved at least every 10), and the books since the top of the hour, when Kalshi sends fresh
    // snapshots of every book.
    void start(int64_t now_ms);

    // Everything received at or before `now_ms`. The recorder's reports of lost book messages are applied in time
    // order with the book messages, so the snapshots it asks for afterwards restore trust.
    void catch_up(int64_t now_ms);

    const Market& market() const { return market_; }
    const KalshiBooks& books() const { return books_; }

private:
    StreamTail i5_, i1_, book_, list_, events_;
    Market market_;
    KalshiBooks books_{false};  // the recorder's files: its gap events, not sequence numbers, say what was lost
};
