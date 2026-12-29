#pragma once
// The engine's own feed of Kalshi's KXBTCD order books and the relayed settlement index, on a WebSocket of its own
// (MarketFeedState says what is subscribed and how lost messages are repaired). The markets come from Kalshi's REST
// list every minute and each second from 1 to 5 seconds after each hour (then at 10), since an hourly event's markets
// open on the hour: those still open that settle within `horizon`, and that `want` accepts if set.
//
// check_book compares one book with Kalshi's REST copy, as the recorder checks its books (Decision 33): they match if
// the REST copy equals the feed's book as it was when the request went out, or at any change from then until 2 seconds
// after the reply.
#include "market_feed_state.hpp"
#include "ws.hpp"
#include <functional>

class MarketFeed {
public:
    MarketFeed(asio::io_context& io, asio::ssl::context& tls, Rest& rest, const Signer* signer,
               std::chrono::seconds horizon = std::chrono::hours(2), std::chrono::seconds list_every = std::chrono::seconds(60));
    MarketFeed(const MarketFeed&) = delete;
    MarketFeed& operator=(const MarketFeed&) = delete;

    std::function<void(const std::string&)> log;              // each event, one line
    std::function<bool(const MarketInfo&)> want;              // which listed markets to follow; all if unset

    // Lists the markets, connects and keeps both going. True once every wanted book is trusted, within `wait`.
    asio::awaitable<bool> start(std::chrono::seconds wait = std::chrono::seconds(15));
    // The REST market list, now (start and the minute loop call it). False if Kalshi didn't answer with one.
    asio::awaitable<bool> refresh_markets();
    // Waits until every wanted book is trusted; false if that takes longer than `wait`.
    asio::awaitable<bool> wait_trusted(std::chrono::milliseconds wait);

    struct BookCheck {
        std::string ticker, detail;
        bool matched = false;
        int64_t took_ms = 0;   // from sending the request to the match, or to giving up
    };
    asio::awaitable<BookCheck> check_book(const std::string& ticker);

    // Drops the connection, as a network fault would (for tests): it reconnects and subscribes again by itself.
    void drop_connection(const std::string& why) { socket_.reconnect(why); }
    // For tests: the next order book message is dropped, as if lost on the way.
    void lose_next_book_message() { state_.lose_next_book_message(); }
    // Closes the connection and stops the loops. Destroy the MarketFeed only once stopped() is true.
    void stop();
    bool stopped() const { return !socket_.running() && tasks_ == 0; }

    const MarketFeedState& state() const { return state_; }
    const KalshiSocket& socket() const { return socket_; }
    int lists() const { return lists_; }   // market lists read

private:
    asio::awaitable<void> list_loop();
    asio::awaitable<void> tick_loop();
    void send_all(std::vector<std::string> cmds);
    void flush_notes();
    void say(const std::string& line) {
        if (log) log(line);
    }

    Rest& rest_;
    std::chrono::seconds horizon_, list_every_;
    MarketFeedState state_;
    KalshiSocket socket_;
    std::map<std::string, std::vector<Depth>> watching_;   // books under check_book: each state seen since its request
    bool stopping_ = false, started_ = false;
    int tasks_ = 0, lists_ = 0;
    asio::steady_timer list_timer_, tick_timer_;
};
