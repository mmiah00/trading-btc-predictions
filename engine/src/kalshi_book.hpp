#pragma once
// Kalshi's KXBTCD markets and order books, rebuilt from the recorder's lines (recorder/README.md, "Data format" and
// "Rebuilding books"). Each line is {"r": receive ns, "c": connection, "d": the message as Kalshi sent it}, so the same
// messages from the engine's own WebSocket can feed this later.
//
//   kalshi_market_list  the REST market list: ticker, event, strike, open and close times
//   kalshi_book         orderbook_snapshot replaces a market's book; orderbook_delta changes one level
//
// A book is trusted only from a snapshot on the current connection with no lost message since. A new connection, lost
// messages, or a change that takes a level below zero leaves it untrusted until its next snapshot (Kalshi sends fresh
// ones after each hour, on reconnecting, and after the recorder sees a gap).
//
// Lost messages show as a jump in the subscription's sequence numbers. Straight from Kalshi that check is exact. The
// recorder's book files leave out Kalshi's acknowledgments, which share the numbering (one arrives each time the
// recorder adds markets), so for them the recorder's own "gap" events, from its check of every message, say when
// messages were lost (recorder_book_gap, lost()).
// Prices are integer 1/10,000 dollars and sizes integer 1/100 contracts (money.hpp).
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct MarketInfo {
    std::string ticker, event, status;
    double strike = 0;            // floor_strike: YES if the settlement average is above it
    int64_t open_ms = 0, close_ms = 0;
};

// Best YES bid and ask. -1 where that side is empty. The YES ask is 1 minus the best NO bid.
struct Quote {
    int64_t bid_e4 = -1, ask_e4 = -1;
    int64_t bid_size_e2 = 0, ask_size_e2 = 0;
};

class KalshiBooks {
public:
    // check_sequence: distrust every book when sequence numbers jump (messages straight from Kalshi).
    explicit KalshiBooks(bool check_sequence = true) : check_sequence_(check_sequence) {}

    void market_list(std::string_view line);
    void book(std::string_view line);

    // The markets settling at `close_ms`, by strike from low to high.
    std::vector<const MarketInfo*> event_markets(int64_t close_ms) const;
    const MarketInfo* market(const std::string& ticker) const;

    // The best YES bid and ask; nullopt when the book isn't trusted (see above).
    std::optional<Quote> quote(const std::string& ticker) const;

    // Messages were lost: every book is untrusted until its next snapshot.
    void lost();

    int64_t last_recv_ns() const { return last_ns_; }   // the newest book message, any market
    uint64_t gaps() const { return gaps_; }              // losses and inconsistent changes that cost trust
    uint64_t jumps() const { return jumps_; }            // sequence jumps seen, lost or not
    size_t markets() const { return markets_.size(); }

private:
    struct Book {
        std::map<int64_t, int64_t> yes, no;  // price -> size: bids to buy YES, and bids to buy NO
        int64_t snapshot_clock = 0;
        bool trusted = false;
    };
    void distrust_all();

    std::unordered_map<std::string, MarketInfo> markets_;
    std::unordered_map<std::string, Book> books_;
    std::unordered_map<int64_t, int64_t> seq_;  // subscription -> last sequence number, on this connection
    bool check_sequence_;
    int64_t conn_ = -1, last_ns_ = 0;
    uint64_t gaps_ = 0, jumps_ = 0;
};

// Whether a recorder_events line reports lost order book messages: {"d":{"kind":"gap","feed":"kalshi_markets",
// "detail":{"channel":"orderbook_delta",...}}}. Gaps in other channels (ticker, trades) don't touch the books.
bool recorder_book_gap(std::string_view line);
