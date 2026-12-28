#pragma once
#include "signer.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;

// Where to send requests. Only Kalshi's demo exchange is defined: the engine cannot reach real money until someone
// deliberately adds that address (Plan Phase 4).
struct Venue {
    std::string name, rest_host, ws_host, prefix = "/trade-api/v2", ws_path = "/trade-api/ws/v2";
};
inline Venue demo_venue() { return {"demo", "external-api.demo.kalshi.co", "external-api-ws.demo.kalshi.co"}; }

struct HttpReply {
    int status = 0;          // 0: no reply (timeout or dropped connection). For a write, the outcome is then unknown.
    std::string body, error;
    int64_t sent_ns = 0, recv_ns = 0;
};

// Signed HTTPS requests over kept-alive connections. Runs on one io_context thread, like the recorder.
// A GET that fails on a reused connection is tried once more on a new one. Writes are never resent here: if one gets
// no reply, the caller must look the order up (TRADING-MECHANISM Section 6).
class Rest {
public:
    Rest(asio::ssl::context& tls, Venue v, const Signer* signer, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    ~Rest();
    // `path` follows the prefix and may have a query string, e.g. "/portfolio/orders?status=resting".
    asio::awaitable<HttpReply> call(beast::http::verb method, std::string path, std::string body = "");
    const Venue& venue() const { return v_; }

private:
    struct Conn;
    asio::awaitable<std::unique_ptr<Conn>> open();

    asio::ssl::context& tls_;
    Venue v_;
    const Signer* signer_;
    std::chrono::milliseconds timeout_;
    std::vector<std::unique_ptr<Conn>> idle_;
};
