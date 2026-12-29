#include "ws.hpp"
#include <simdjson.h>
#include <utility>

using asio::use_awaitable;
using tcp = asio::ip::tcp;
namespace http = beast::http;
namespace websocket = beast::websocket;
using namespace std::chrono_literals;

KalshiSocket::KalshiSocket(asio::io_context& io, asio::ssl::context& tls, KalshiVenue v, const Signer* signer, Handlers h,
                           std::chrono::seconds stall)
    : io_(io), tls_(tls), v_(std::move(v)), signer_(signer), h_(std::move(h)), stall_(stall), backoff_(io) {}

void KalshiSocket::start() {
    running_ = true;
    asio::co_spawn(io_, run(), asio::detached);
}

void KalshiSocket::stop() {
    stopping_ = true;
    backoff_.cancel();
    reconnect("stopped");
}

asio::awaitable<void> KalshiSocket::run() {
    int failures = 0;
    while (!stopping_) {
        const int64_t began = wall_ns();
        std::string why;
        try {
            co_await session();
        } catch (const std::exception& e) {
            why = e.what();
        }
        if (!close_reason_.empty()) why = std::exchange(close_reason_, {});
        const bool was_connected = ws_ != nullptr;
        ws_.reset();
        outbox_.clear();
        writing_ = false;
        if (was_connected && h_.disconnected) h_.disconnected(why);
        else if (h_.disconnected) h_.disconnected("could not connect: " + why);
        if (stopping_) break;
        failures = wall_ns() - began > 60'000'000'000 ? 0 : failures + 1;
        backoff_.expires_after(std::chrono::milliseconds(std::min(30'000, 250 << std::min(failures, 7))));
        try {
            co_await backoff_.async_wait(use_awaitable);
        } catch (const std::exception&) {
        }
    }
    running_ = false;
}

asio::awaitable<void> KalshiSocket::session() {
    auto ex = co_await asio::this_coro::executor;
    auto ws = std::make_shared<Ws>(ex, tls_);
    auto& sock = beast::get_lowest_layer(*ws);
    auto& tls = ws->next_layer();
    if (!SSL_set_tlsext_host_name(tls.native_handle(), v_.ws_host.c_str())) throw std::runtime_error("SNI failed");
    tls.set_verify_mode(asio::ssl::verify_peer);
    tls.set_verify_callback(asio::ssl::host_name_verification(v_.ws_host));
    tcp::resolver resolver(ex);
    auto addrs = co_await resolver.async_resolve(v_.ws_host, "443", use_awaitable);
    sock.expires_after(15s);
    co_await sock.async_connect(addrs, use_awaitable);
    sock.socket().set_option(tcp::no_delay(true));
    co_await tls.async_handshake(asio::ssl::stream_base::client, use_awaitable);
    sock.expires_never();
    ws->set_option(websocket::stream_base::timeout{15s, std::chrono::duration_cast<std::chrono::seconds>(stall_), true});
    ws->read_message_max(64u << 20);
    ws->set_option(websocket::stream_base::decorator([this](websocket::request_type& r) {
        r.set(http::field::user_agent, "kalshi-engine/1.0");
        if (signer_)
            for (auto& [k, val] : signer_->headers("GET", v_.ws_path, wall_ns() / 1'000'000)) r.set(k, val);
    }));
    // Kalshi's heartbeat pings count as signs of life.
    ws->control_callback([this](websocket::frame_type, beast::string_view) { last_frame_ns_ = wall_ns(); });
    websocket::response_type res;
    try {
        co_await ws->async_handshake(res, v_.ws_host, v_.ws_path, use_awaitable);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string(e.what()) + " (HTTP " + std::to_string(res.result_int()) + ")");
    }
    if (stopping_) co_return;
    ws_ = ws;
    ++connections_;
    last_frame_ns_ = wall_ns();
    ++tasks_;
    asio::co_spawn(ex, watchdog(ws), asio::detached);
    if (h_.connected) h_.connected();

    beast::flat_buffer buf;
    for (;;) {
        co_await ws->async_read(buf, use_awaitable);
        const int64_t t = wall_ns();
        last_frame_ns_ = t;
        std::string msg;
        msg.reserve(buf.size() + simdjson::SIMDJSON_PADDING);
        msg.assign(static_cast<const char*>(buf.data().data()), buf.size());
        buf.consume(buf.size());
        if (h_.message) h_.message(t, std::move(msg));
    }
}

asio::awaitable<void> KalshiSocket::watchdog(std::shared_ptr<Ws> ws) {
    try {
        while (ws == ws_) {
            asio::steady_timer t(co_await asio::this_coro::executor, 1s);
            co_await t.async_wait(use_awaitable);
            if (ws == ws_ && wall_ns() - last_frame_ns_ > std::chrono::duration_cast<std::chrono::nanoseconds>(stall_).count())
                reconnect("nothing from Kalshi for " + std::to_string(stall_.count()) + " s");
        }
    } catch (const std::exception&) {
    }
    --tasks_;
}

void KalshiSocket::reconnect(const std::string& why) {
    if (!ws_ || !close_reason_.empty()) return;
    close_reason_ = why;
    beast::get_lowest_layer(*ws_).cancel();
    beast::get_lowest_layer(*ws_).close();
}

void KalshiSocket::send(std::string msg) {
    if (!ws_) return;
    outbox_.push_back(std::move(msg));
    if (!writing_) {
        writing_ = true;
        ++tasks_;
        asio::co_spawn(io_, write_loop(ws_), asio::detached);
    }
}

asio::awaitable<void> KalshiSocket::write_loop(std::shared_ptr<Ws> ws) {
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
    --tasks_;
}
