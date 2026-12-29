#pragma once
// The engine's own feed of Kalshi's order books and the settlement index, without the network: what to subscribe to,
// what each message means, and when to ask for fresh snapshots. MarketFeed (market_feed.hpp) runs it on a WebSocket of
// its own, so the engine no longer waits for the recorder's files (flushed every 5 seconds).
//
//   orderbook_delta           the wanted markets (MarketFeed: KXBTCD's, settling in the next two hours): a snapshot of
//                             each book, then every change, rebuilt by KalshiBooks
//   cfbenchmarks_value, _5hz  the settlement index Kalshi relays, each second and five times a second (Market)
//
// Sequence numbers run per subscription, and Kalshi's acknowledgments of added markets take numbers too, so every
// message with a sid and seq is counted (as the recorder does). A jump in the order book subscription means lost
// changes: every book is untrusted until fresh snapshots arrive. They are asked for at once, or, if the last request
// was under 5 seconds ago, when that time is up (tick). tick also asks again for any book still untrusted 5 seconds
// after its market was subscribed or its snapshot asked for (a lost reply, or a change Kalshi's book and ours
// disagree on). A new connection starts every book again from its snapshot.
#include "kalshi_book.hpp"
#include "market.hpp"
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class MarketFeedState {
public:
    static constexpr int64_t kSnapshotEveryNs = 5'000'000'000;

    // A new connection (`conn` counts them): everything is subscribed again. Returns the commands to send.
    std::vector<std::string> on_connected(int conn, int64_t now_ns);
    void on_disconnected();

    // The REST market list (GET /markets): its KXBTCD markets that haven't closed by `now_ns`, those `want` accepts
    // if given, become the ones wanted. Markets no longer wanted stay subscribed; Kalshi drops them once settled. Those
    // that closed over an hour ago are forgotten, books and all.
    // Returns the commands to send: the first subscription, or the new markets added to it once Kalshi has
    // acknowledged it. An unreadable list changes nothing.
    std::vector<std::string> set_markets(std::string_view rest_body, int64_t now_ns,
                                         const std::function<bool(const MarketInfo&)>& want = {});

    // One message from the socket. Returns the commands to send (a snapshot request after a gap, markets that were
    // waiting for the subscription's acknowledgment).
    std::vector<std::string> on_message(int64_t recv_ns, std::string_view msg);

    // Snapshot requests whose time has come (see above). Call it about once a second.
    std::vector<std::string> tick(int64_t now_ns);

    const KalshiBooks& books() const { return books_; }
    const Market& market() const { return market_; }
    const std::set<std::string>& wanted() const { return wanted_; }
    size_t trusted() const;          // wanted markets whose book is trusted
    bool subscribed() const;         // Kalshi acknowledged the order book subscription on this connection
    bool all_trusted() const { return subscribed() && !wanted_.empty() && trusted() == wanted_.size(); }
    uint64_t errors() const { return errors_; }           // error messages from Kalshi; the caller reconnects
    const std::string& error() const { return error_; }   // the last one
    uint64_t gaps() const { return gaps_; }               // jumps in the order book subscription's sequence numbers
    uint64_t index_gaps() const { return index_gaps_; }   // the same for the index (nothing to repair: values are whole)
    uint64_t snapshot_requests() const { return requests_; }
    uint64_t messages() const { return messages_; }
    int64_t last_book_ns() const { return books_.last_recv_ns(); }
    int64_t last_index_ns() const { return last_index_ns_; }
    // Lines for the log since the last call.
    std::vector<std::string> take_notes();

    // For tests: the next order book message is dropped, as if lost on the way.
    void lose_next_book_message() { lose_next_ = true; }

private:
    std::vector<std::string> sync(int64_t now_ns);
    std::string snapshot_request(int64_t now_ns, const std::set<std::string>& tickers, const std::string& why);
    std::string command(const std::string& cmd, const std::string& params);
    std::optional<int64_t> book_sid() const;
    // Subscribed markets whose snapshot may be asked for: those still wanted that haven't closed by `now_ns`.
    std::set<std::string> live_subscribed(int64_t now_ns) const;

    KalshiBooks books_{false};   // sequence numbers are checked here, with the acknowledgments counted
    Market market_;
    std::set<std::string> wanted_, subscribed_;
    std::map<std::string, int64_t> asked_ns_;   // market -> when it was subscribed or its snapshot last asked for
    std::map<std::string, int64_t> sids_;       // channel -> subscription
    std::map<int64_t, int64_t> seq_;            // subscription -> last sequence number
    int conn_ = 0, next_id_ = 1;
    bool book_sent_ = false, pending_snapshot_ = false, lose_next_ = false;
    int64_t last_request_ns_ = 0, last_index_ns_ = 0;
    uint64_t gaps_ = 0, index_gaps_ = 0, requests_ = 0, messages_ = 0, errors_ = 0;
    std::string error_;
    std::vector<std::string> notes_;
};
