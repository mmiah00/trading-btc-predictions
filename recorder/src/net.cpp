#include "net.hpp"
#include "util.hpp"
#include <simdjson.h>
#include <utility>

using asio::use_awaitable;
using tcp = asio::ip::tcp;
namespace http = beast::http;
namespace websocket = beast::websocket;
using namespace std::chrono_literals;

static void prepare_tls(auto& s, const std::string& host) {
    if (!SSL_set_tlsext_host_name(s.native_handle(), host.c_str())) throw std::runtime_error("SNI failed");
    s.set_verify_mode(asio::ssl::verify_peer);
    s.set_verify_callback(asio::ssl::host_name_verification(host));
}

asio::awaitable<void> sleep_for(std::chrono::milliseconds d) {
    asio::steady_timer t(co_await asio::this_coro::executor, d);
    co_await t.async_wait(use_awaitable);
}

void Feed::start() { asio::co_spawn(ctx_.io, run(), asio::detached); }

asio::awaitable<void> Feed::run() {
    int failures = 0;
    for (;;) {
        // Process-unique and increasing across restarts.
        conn_ = uint64_t(now_ns() / 1'000'000);
        int64_t began = now_ns();
        std::string why;
        try {
            co_await session();
        } catch (const std::exception& e) {
            why = e.what();
        }
        if (!close_reason_.empty()) why = std::exchange(close_reason_, {});
        ws_.reset();
        outbox_.clear();
        writing_ = false;
        log_line(cfg_.name + " disconnected: " + why);
        event("disconnect", json_quote(why));
        failures = now_ns() - began > 60'000'000'000 ? 0 : failures + 1;
        co_await sleep_for(std::chrono::milliseconds(std::min(30'000, 250 << std::min(failures, 7))));
    }
}

asio::awaitable<void> Feed::session() {
    auto ex = co_await asio::this_coro::executor;
    auto ws = std::make_shared<Ws>(ex, ctx_.tls);
    auto& sock = beast::get_lowest_layer(*ws);
    prepare_tls(ws->next_layer(), cfg_.host);
    tcp::resolver resolver(ex);
    auto addrs = co_await resolver.async_resolve(cfg_.host, "443", use_awaitable);
    sock.expires_after(15s);
    co_await sock.async_connect(addrs, use_awaitable);
    sock.socket().set_option(tcp::no_delay(true));
    co_await ws->next_layer().async_handshake(asio::ssl::stream_base::client, use_awaitable);
    sock.expires_never();
    // Beast answers pings itself and sends its own when the line is quiet.
    ws->set_option(websocket::stream_base::timeout{15s, 30s, true});
    ws->read_message_max(64u << 20);
    ws->set_option(websocket::stream_base::decorator([this](websocket::request_type& r) {
        r.set(http::field::user_agent, "market-data-recorder/1.0");
        if (cfg_.signer)
            for (auto& [k, v] : cfg_.signer->headers("GET", cfg_.path)) r.set(k, v);
    }));
    websocket::response_type res;
    try {
        co_await ws->async_handshake(res, cfg_.host, cfg_.path, use_awaitable);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string(e.what()) + " (HTTP " + std::to_string(res.result_int()) + ")");
    }
    ws_ = ws;
    last_msg_ns_ = now_ns();
    log_line(cfg_.name + " connected");
    event("connect");
    asio::co_spawn(ex, watchdog(ws), asio::detached);
    on_connect();

    beast::flat_buffer buf;
    for (;;) {
        co_await ws->async_read(buf, use_awaitable);
        int64_t t = now_ns();
        last_msg_ns_ = t;
        std::string msg;
        msg.reserve(buf.size() + simdjson::SIMDJSON_PADDING);
        msg.assign(static_cast<const char*>(buf.data().data()), buf.size());
        buf.consume(buf.size());
        on_message(t, std::move(msg));
    }
}

asio::awaitable<void> Feed::watchdog(std::shared_ptr<Ws> ws) {
    while (ws == ws_) {
        co_await sleep_for(1s);
        if (ws == ws_ && now_ns() - last_msg_ns_ > int64_t(cfg_.stall_seconds) * 1'000'000'000)
            reconnect("no data for " + std::to_string(cfg_.stall_seconds) + "s");
    }
}

void Feed::reconnect(const std::string& why) {
    if (!ws_ || !close_reason_.empty()) return;
    close_reason_ = why;
    beast::get_lowest_layer(*ws_).cancel();
    beast::get_lowest_layer(*ws_).close();
}

void Feed::send(std::string msg) {
    if (!ws_) return;
    outbox_.push_back(std::move(msg));
    if (!writing_) {
        writing_ = true;
        asio::co_spawn(ctx_.io, write_loop(ws_), asio::detached);
    }
}

asio::awaitable<void> Feed::write_loop(std::shared_ptr<Ws> ws) {
    try {
        while (ws == ws_ && !outbox_.empty()) {
            std::string m = std::move(outbox_.front());
            outbox_.pop_front();
            ws->text(true);
            co_await ws->async_write(asio::buffer(m), use_awaitable);
        }
    } catch (const std::exception& e) {
        if (ws == ws_) reconnect(std::string("write failed: ") + e.what());
    }
    if (ws == ws_) writing_ = false;
}

asio::awaitable<HttpResult> http_get(Context& ctx, std::string host, std::string target) {
    auto ex = co_await asio::this_coro::executor;
    asio::ssl::stream<beast::tcp_stream> s(ex, ctx.tls);
    prepare_tls(s, host);
    auto& sock = beast::get_lowest_layer(s);
    tcp::resolver resolver(ex);
    auto addrs = co_await resolver.async_resolve(host, "443", use_awaitable);
    sock.expires_after(20s);
    co_await sock.async_connect(addrs, use_awaitable);
    co_await s.async_handshake(asio::ssl::stream_base::client, use_awaitable);
    http::request<http::empty_body> req{http::verb::get, target, 11};
    req.set(http::field::host, host);
    req.set(http::field::user_agent, "market-data-recorder/1.0");
    HttpResult out;
    out.sent_ns = now_ns();
    co_await http::async_write(s, req, use_awaitable);
    beast::flat_buffer buf;
    http::response_parser<http::string_body> p;
    p.body_limit(64u << 20);
    co_await http::async_read_header(s, buf, p, use_awaitable);
    out.recv_ns = now_ns();
    co_await http::async_read(s, buf, p, use_awaitable);
    out.status = p.get().result_int();
    out.body = std::move(p.get().body());
    co_return out;
}
