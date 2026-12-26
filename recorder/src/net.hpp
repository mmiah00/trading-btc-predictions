#pragma once
#include "signer.hpp"
#include "writer.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <deque>
#include <memory>
#include <string>

namespace asio = boost::asio;
namespace beast = boost::beast;

struct Context {
    asio::io_context& io;
    asio::ssl::context& tls;
    Writer& writer;
};

// A WebSocket feed that reconnects forever. Everything runs on the single network
// thread, so subclasses need no locking.
class Feed {
public:
    struct Config {
        std::string name, host, path;
        const Signer* signer = nullptr;  // set for signed handshakes
        int stall_seconds = 30;          // reconnect if no message arrives for this long
    };
    Feed(Context& ctx, Config cfg) : ctx_(ctx), cfg_(std::move(cfg)) {}
    virtual ~Feed() = default;
    void start();
    void reconnect(const std::string& why);

protected:
    virtual void on_connect() = 0;
    // `msg` has simdjson padding reserved after its end.
    virtual void on_message(int64_t recv_ns, std::string&& msg) = 0;

    void send(std::string msg);
    bool connected() const { return ws_ != nullptr; }
    uint64_t conn() const { return conn_; }
    void event(const std::string& kind, const std::string& detail = "null") {
        ctx_.writer.event(kind, cfg_.name, conn_, detail);
    }

    Context& ctx_;
    Config cfg_;

private:
    using Ws = beast::websocket::stream<asio::ssl::stream<beast::tcp_stream>>;
    asio::awaitable<void> run();
    asio::awaitable<void> session();
    asio::awaitable<void> write_loop(std::shared_ptr<Ws> ws);
    asio::awaitable<void> watchdog(std::shared_ptr<Ws> ws);

    std::shared_ptr<Ws> ws_;
    std::deque<std::string> outbox_;
    bool writing_ = false;
    int64_t last_msg_ns_ = 0;
    uint64_t conn_ = 0;
    std::string close_reason_;
};

struct HttpResult {
    int status = 0;
    std::string body;
    int64_t sent_ns = 0, recv_ns = 0;  // around the request itself, excluding connection setup
};
asio::awaitable<HttpResult> http_get(Context& ctx, std::string host, std::string target);
asio::awaitable<void> sleep_for(std::chrono::milliseconds d);
