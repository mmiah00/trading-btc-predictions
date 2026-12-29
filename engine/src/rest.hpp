#pragma once
#include "signer.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;

// Where to send requests. Kalshi answers reads (GET) only on a separate host and refuses them on the trading host
// with HTTP 410 read_endpoint_moved (seen December 29, 2026).
//
// Only the demo exchange can take orders. The real exchange is here for market data alone: its venue is read-only,
// Rest refuses anything but GET on it (before sending), and it names no trading host. The engine cannot reach real
// money until someone deliberately adds that address (Plan Phase 4).
struct KalshiVenue {
    std::string name, rest_host, ws_host, read_host, prefix = "/trade-api/v2", ws_path = "/trade-api/ws/v2";
    bool read_only = false;
};
inline KalshiVenue demo_venue() {
    return {"demo", "external-api.demo.kalshi.co", "external-api-ws.demo.kalshi.co", "external-api-read.demo.kalshi.co"};
}
// Kalshi's real exchange, for its market data (the same hosts as the recorder's): books, the relayed index, the
// market list. No orders.
inline KalshiVenue prod_data_venue() {
    KalshiVenue v{"production market data", "external-api-read.kalshi.com", "external-api-ws.kalshi.com", "external-api-read.kalshi.com"};
    v.read_only = true;
    return v;
}

struct HttpReply {
    int status = 0;          // 0: no reply (timeout or dropped connection). For a write, the outcome is then unknown.
    std::string body, error;
    int64_t sent_ns = 0, recv_ns = 0;
};

// Signed HTTPS requests over kept-alive connections, reads to the read host and writes to the trading host. Runs on
// one io_context thread, like the recorder.
// A GET that fails on a reused connection is tried once more on a new one. Writes are never resent here: if one gets
// no reply, the caller must look the order up (TRADING-MECHANISM Section 6).
class Rest {
public:
    Rest(asio::ssl::context& tls, KalshiVenue v, const Signer* signer, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    ~Rest();
    // `path` follows the prefix and may have a query string, e.g. "/portfolio/orders?status=resting". On a
    // read-only venue anything but GET throws, and nothing is sent.
    asio::awaitable<HttpReply> call(beast::http::verb method, std::string path, std::string body = "");
    const KalshiVenue& venue() const { return v_; }
    // How long a connection or a reply may take before the request counts as unanswered.
    void set_timeout(std::chrono::milliseconds t) { timeout_ = t; }
    std::chrono::milliseconds timeout() const { return timeout_; }
    // Replies Kalshi refused for rate (HTTP 429), and the time spent waiting to retry reads, since the start.
    int rate_limited() const { return rate_limited_; }
    int64_t rate_wait_ms() const { return rate_wait_ms_; }

private:
    struct Conn;
    asio::awaitable<std::unique_ptr<Conn>> open(const std::string& host);

    asio::ssl::context& tls_;
    KalshiVenue v_;
    const Signer* signer_;
    std::chrono::milliseconds timeout_;
    std::map<std::string, std::vector<std::unique_ptr<Conn>>> idle_;  // by host
    int rate_limited_ = 0;
    int64_t rate_wait_ms_ = 0;
};
