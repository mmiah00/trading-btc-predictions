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

// Where to send requests. Only Kalshi's demo exchange is defined: the engine cannot reach real money until someone
// deliberately adds that address (Plan Phase 4). Kalshi answers reads (GET) only on a separate host and refuses them
// on the trading host with HTTP 410 read_endpoint_moved (seen December 29, 2026).
struct Venue {
    std::string name, rest_host, ws_host, read_host, prefix = "/trade-api/v2", ws_path = "/trade-api/ws/v2";
};
inline Venue demo_venue() {
    return {"demo", "external-api.demo.kalshi.co", "external-api-ws.demo.kalshi.co", "external-api-read.demo.kalshi.co"};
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
    Rest(asio::ssl::context& tls, Venue v, const Signer* signer, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    ~Rest();
    // `path` follows the prefix and may have a query string, e.g. "/portfolio/orders?status=resting".
    asio::awaitable<HttpReply> call(beast::http::verb method, std::string path, std::string body = "");
    const Venue& venue() const { return v_; }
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
    Venue v_;
    const Signer* signer_;
    std::chrono::milliseconds timeout_;
    std::map<std::string, std::vector<std::unique_ptr<Conn>>> idle_;  // by host
    int rate_limited_ = 0;
    int64_t rate_wait_ms_ = 0;
};
