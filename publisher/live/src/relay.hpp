#pragma once
// The WebSocket to the dashboard's Worker (/publish), kept open forever: it reconnects after any failure, waiting
// 1, 2, 4 ... 30 seconds. Every request carries the publish token and, when set, the Cloudflare Access service
// token, so it passes the login in front of the site. The Worker answers a message that fails the data contract
// with {"type":"rejected","reason":...}; those are logged.
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>

namespace asio = boost::asio;

struct RelayConfig {
    std::string site;  // https://... or http://127.0.0.1:8787 for a local relay
    std::string token, access_id, access_secret;
};

// The host, port and whether to use TLS for a site address; throws if it isn't http(s)://host[:port].
struct Endpoint {
    std::string host, port;
    bool tls = true;
};
Endpoint parse_site(const std::string& site);

class Relay {
public:
    Relay(asio::io_context& io, asio::ssl::context& tls, RelayConfig cfg, std::function<void()> on_open);
    void start();
    void stop();
    // Queued while connected; dropped while not (the next connection starts with the full state).
    void send(std::string msg);
    bool open() const { return open_; }
    uint64_t sent() const { return sent_; }
    uint64_t rejected() const { return rejected_; }

private:
    asio::awaitable<void> run();
    template <class Ws> asio::awaitable<void> session(Ws& ws, const Endpoint& ep);
    template <class Ws> asio::awaitable<void> reader(Ws& ws);
    template <class Ws> asio::awaitable<void> writer(Ws& ws);
    void on_text(const std::string& text);

    asio::io_context& io_;
    asio::ssl::context& tls_;
    RelayConfig cfg_;
    std::function<void()> on_open_;
    asio::steady_timer wake_;
    std::deque<std::string> outbox_;
    bool open_ = false, stopping_ = false;
    uint64_t sent_ = 0, rejected_ = 0;
    int64_t rejected_logged_minute_ = -1;
    int rejected_logged_ = 0;
};
