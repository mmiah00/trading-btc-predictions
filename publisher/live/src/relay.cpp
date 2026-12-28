#include "relay.hpp"
#include "util.hpp"
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <simdjson.h>
#include <random>
#include <type_traits>

namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using asio::use_awaitable;
using namespace std::chrono_literals;
using namespace asio::experimental::awaitable_operators;

namespace {
// A failure in a few words: a network error's own message, without Boost's source location.
std::string describe(const std::exception& e) {
    if (auto* s = dynamic_cast<const boost::system::system_error*>(&e)) return s->code().message();
    if (auto* m = dynamic_cast<const asio::multiple_exceptions*>(&e)) {  // the reader and writer both stopped
        try {
            std::rethrow_exception(m->first_exception());
        } catch (const std::exception& first) {
            return describe(first);
        } catch (...) {
        }
    }
    return e.what();
}
}  // namespace

Endpoint parse_site(const std::string& site) {
    Endpoint ep;
    std::string rest;
    if (site.rfind("https://", 0) == 0) {
        rest = site.substr(8);
        ep.port = "443";
    } else if (site.rfind("http://", 0) == 0) {
        rest = site.substr(7);
        ep.port = "80";
        ep.tls = false;
    } else {
        throw std::invalid_argument("RELAY_URL must start with https:// (or http:// for a local relay)");
    }
    rest = rest.substr(0, rest.find('/'));
    const auto colon = rest.find(':');
    ep.host = rest.substr(0, colon);
    if (colon != std::string::npos) ep.port = rest.substr(colon + 1);
    if (ep.host.empty() || ep.port.empty()) throw std::invalid_argument("RELAY_URL has no host");
    return ep;
}

Relay::Relay(asio::io_context& io, asio::ssl::context& tls, RelayConfig cfg, std::function<void()> on_open)
    : io_(io), tls_(tls), cfg_(std::move(cfg)), on_open_(std::move(on_open)), wake_(io) {}

void Relay::start() { asio::co_spawn(io_, run(), asio::detached); }

void Relay::stop() {
    stopping_ = true;
    wake_.cancel();
}

void Relay::send(std::string msg) {
    if (!open_) return;
    if (outbox_.size() >= 300) outbox_.pop_front();  // the network can't keep up: drop the oldest
    outbox_.push_back(std::move(msg));
    wake_.cancel();
}

asio::awaitable<void> Relay::run() {
    const Endpoint ep = parse_site(cfg_.site);
    std::mt19937 rng(std::random_device{}());
    int failures = 0;
    while (!stopping_) {
        const auto began = std::chrono::steady_clock::now();
        std::string why = "closed";
        try {
            if (ep.tls) {
                websocket::stream<asio::ssl::stream<beast::tcp_stream>> ws(io_, tls_);
                co_await session(ws, ep);
            } else {
                websocket::stream<beast::tcp_stream> ws(io_);
                co_await session(ws, ep);
            }
        } catch (const std::exception& e) {
            why = describe(e);
        }
        open_ = false;
        outbox_.clear();
        if (stopping_) break;
        if (std::chrono::steady_clock::now() - began > 60s) failures = 0;  // it had been working
        const double wait = std::min(30.0, double(1 << std::min(failures, 5))) * std::uniform_real_distribution<>(0.75, 1.25)(rng);
        ++failures;
        char b[32];
        std::snprintf(b, sizeof b, "%.1f", wait);
        log_line("relay: " + why + "; trying again in " + b + " s");
        asio::steady_timer t(io_, std::chrono::milliseconds(int64_t(wait * 1000)));
        co_await t.async_wait(use_awaitable);
    }
}

template <class Ws>
asio::awaitable<void> Relay::session(Ws& ws, const Endpoint& ep) {
    auto& sock = beast::get_lowest_layer(ws);
    tcp::resolver resolver(io_);
    auto addrs = co_await resolver.async_resolve(ep.host, ep.port, use_awaitable);
    sock.expires_after(15s);
    co_await sock.async_connect(addrs, use_awaitable);
    sock.socket().set_option(tcp::no_delay(true));
    if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(ws.next_layer())>, beast::tcp_stream>) {
        auto& s = ws.next_layer();
        if (!SSL_set_tlsext_host_name(s.native_handle(), ep.host.c_str())) throw std::runtime_error("TLS setup failed");
        s.set_verify_mode(asio::ssl::verify_peer);
        s.set_verify_callback(asio::ssl::host_name_verification(ep.host));
        co_await s.async_handshake(asio::ssl::stream_base::client, use_awaitable);
    }
    sock.expires_never();
    // Beast sends a ping when the line is quiet for 10 s and gives up after 20 s without an answer.
    ws.set_option(websocket::stream_base::timeout{15s, 20s, true});
    ws.set_option(websocket::stream_base::decorator([this](websocket::request_type& r) {
        r.set(http::field::user_agent, "where-btc-publisher/1.0");  // workers.dev turns away clients without one
        r.set(http::field::authorization, "Bearer " + cfg_.token);
        if (!cfg_.access_id.empty()) {
            r.set("CF-Access-Client-Id", cfg_.access_id);
            r.set("CF-Access-Client-Secret", cfg_.access_secret);
        }
    }));
    websocket::response_type res;
    const bool default_port = ep.port == (ep.tls ? "443" : "80");
    try {
        co_await ws.async_handshake(res, default_port ? ep.host : ep.host + ":" + ep.port, "/publish", use_awaitable);
    } catch (const std::exception& e) {
        const int code = res.result_int();
        const bool plain = std::string(res[http::field::content_type]).rfind("text/plain", 0) == 0;
        if (code == 403 && plain) throw std::runtime_error("the relay refused the publish token (403): check PUBLISH_TOKEN");
        if (code == 302 || code == 401 || code == 403)
            throw std::runtime_error("Cloudflare Access turned it away (HTTP " + std::to_string(code) +
                                     "): check CF_ACCESS_CLIENT_ID and CF_ACCESS_CLIENT_SECRET");
        throw std::runtime_error(describe(e) + (code ? " (HTTP " + std::to_string(code) + ")" : ""));
    }
    open_ = true;
    log_line("relay: connected to " + cfg_.site + "/publish");
    on_open_();  // queues the full state for the relay
    co_await (reader(ws) || writer(ws));
}

template <class Ws>
asio::awaitable<void> Relay::reader(Ws& ws) {
    beast::flat_buffer buf;
    for (;;) {
        co_await ws.async_read(buf, use_awaitable);
        on_text(beast::buffers_to_string(buf.data()));
        buf.consume(buf.size());
    }
}

template <class Ws>
asio::awaitable<void> Relay::writer(Ws& ws) {
    auto cs = co_await asio::this_coro::cancellation_state;
    for (;;) {
        while (!outbox_.empty()) {
            std::string m = std::move(outbox_.front());
            outbox_.pop_front();
            ws.text(true);
            co_await ws.async_write(asio::buffer(m), use_awaitable);
            ++sent_;
        }
        wake_.expires_at(asio::steady_timer::time_point::max());
        boost::system::error_code ec;
        co_await wake_.async_wait(asio::redirect_error(use_awaitable, ec));  // send() wakes it early
        if (cs.cancelled() != asio::cancellation_type::none || stopping_) co_return;
    }
}

void Relay::on_text(const std::string& text) {
    simdjson::dom::parser p;
    simdjson::dom::element e;
    std::string_view type, reason = "?";
    if (p.parse(text).get(e) || e["type"].get(type) || type != "rejected") return;
    if (e["reason"].get(reason)) reason = "?";
    ++rejected_;
    // A fault that rejects every message would fill the log; say it at most 5 times a minute.
    const int64_t minute = wall_ms() / 60'000;
    if (minute != rejected_logged_minute_) rejected_logged_minute_ = minute, rejected_logged_ = 0;
    if (++rejected_logged_ <= 5) log_line("relay rejected a message: " + std::string(reason));
}
