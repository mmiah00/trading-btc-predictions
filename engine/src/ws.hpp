#pragma once
// A signed WebSocket connection to Kalshi that reconnects with backoff, as the recorder's feeds do
// (recorder/src/net.cpp). Everything runs on one io_context thread, so the handlers need no locking.
//
// Kalshi pings after 10 quiet seconds (docs.kalshi.com, "Connection keep-alive") and Beast answers. A connection
// with no frame at all, message or ping, for `stall` is treated as dead and replaced. Subscriptions end with a
// connection, so `connected` must subscribe again each time.
#include "rest.hpp"
#include <deque>
#include <functional>

class KalshiSocket {
public:
    struct Handlers {
        std::function<void()> connected;
        std::function<void(int64_t recv_ns, std::string msg)> message;
        std::function<void(const std::string& why)> disconnected;
    };
    KalshiSocket(asio::io_context& io, asio::ssl::context& tls, KalshiVenue v, const Signer* signer, Handlers h,
                 std::chrono::seconds stall = std::chrono::seconds(30));
    KalshiSocket(const KalshiSocket&) = delete;
    KalshiSocket& operator=(const KalshiSocket&) = delete;

    void start();
    // Closes the connection and stops reconnecting; `disconnected` is still called once.
    void stop();
    // Sends a text message; dropped when not connected.
    void send(std::string msg);
    // Closes the connection; a new one follows after the usual pause.
    void reconnect(const std::string& why);
    bool connected() const { return ws_ != nullptr; }
    int connections() const { return connections_; }   // successful handshakes so far
    // False once stopped and wound down, with no task of its own still pending: only then may it be destroyed.
    bool running() const { return running_ || tasks_ > 0; }

private:
    using Ws = beast::websocket::stream<asio::ssl::stream<beast::tcp_stream>>;
    asio::awaitable<void> run();
    asio::awaitable<void> session();
    asio::awaitable<void> write_loop(std::shared_ptr<Ws> ws);
    asio::awaitable<void> watchdog(std::shared_ptr<Ws> ws);

    asio::io_context& io_;
    asio::ssl::context& tls_;
    KalshiVenue v_;
    const Signer* signer_;
    Handlers h_;
    std::chrono::seconds stall_;
    std::shared_ptr<Ws> ws_;
    std::deque<std::string> outbox_;
    bool writing_ = false, stopping_ = false, running_ = false;
    int64_t last_frame_ns_ = 0;
    int connections_ = 0;
    int tasks_ = 0;   // watchdogs and writers still pending
    std::string close_reason_;
    asio::steady_timer backoff_;
};
