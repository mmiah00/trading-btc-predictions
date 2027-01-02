#include "rest.hpp"

using asio::use_awaitable;
using tcp = asio::ip::tcp;
namespace http = beast::http;

// Connections idle longer than this are closed rather than reused, so a write rarely meets one the server has dropped.
static constexpr int64_t max_idle_ns = 20'000'000'000;

struct Rest::Conn {
    asio::ssl::stream<beast::tcp_stream> s;
    beast::flat_buffer buf;
    int64_t idle_since_ns = 0;
    Conn(const asio::any_io_executor& ex, asio::ssl::context& tls) : s(ex, tls) {}
};

Rest::Rest(asio::ssl::context& tls, KalshiVenue v, const Signer* signer, std::chrono::milliseconds timeout)
    : tls_(tls), v_(std::move(v)), signer_(signer), timeout_(timeout) {}
Rest::~Rest() = default;

asio::awaitable<std::unique_ptr<Rest::Conn>> Rest::open(const std::string& host) {
    auto ex = co_await asio::this_coro::executor;
    auto c = std::make_unique<Conn>(ex, tls_);
    if (!SSL_set_tlsext_host_name(c->s.native_handle(), host.c_str())) throw std::runtime_error("SNI failed");
    c->s.set_verify_mode(asio::ssl::verify_peer);
    c->s.set_verify_callback(asio::ssl::host_name_verification(host));
    tcp::resolver resolver(ex);
    auto addrs = co_await resolver.async_resolve(host, "443", use_awaitable);
    auto& sock = beast::get_lowest_layer(c->s);
    sock.expires_after(timeout_);
    co_await sock.async_connect(addrs, use_awaitable);
    sock.socket().set_option(tcp::no_delay(true));
    co_await c->s.async_handshake(asio::ssl::stream_base::client, use_awaitable);
    co_return c;
}

asio::awaitable<HttpReply> Rest::call(http::verb method, std::string path, std::string body) {
    if (v_.read_only && method != http::verb::get)
        throw std::logic_error(std::string(http::to_string(method)) + " " + path + " refused: " + v_.name + " is read-only");
    HttpReply out;
    int limited = 0;
    const std::string& host = method == http::verb::get && !v_.read_host.empty() ? v_.read_host : v_.rest_host;
    auto& idle = idle_[host];
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::unique_ptr<Conn> c;
        int64_t now = wall_ns();
        while (!idle.empty() && !c) {
            auto k = std::move(idle.back());
            idle.pop_back();
            if (now - k->idle_since_ns < max_idle_ns) c = std::move(k);
        }
        bool reused = c != nullptr;
        out = HttpReply{};
        out.reused = reused;
        try {
            if (!c) c = co_await open(host);
            std::string target = v_.prefix + path;
            http::request<http::string_body> req{method, target, 11};
            req.set(http::field::host, host);
            req.set(http::field::user_agent, "kalshi-engine/1.0");
            req.set(http::field::accept, "application/json");
            if (signer_)
                for (auto& [k, val] : signer_->headers(std::string(http::to_string(method)), target.substr(0, target.find('?')), wall_ns() / 1'000'000))
                    req.set(k, val);
            if (!body.empty()) {
                req.set(http::field::content_type, "application/json");
                req.body() = body;
            }
            req.keep_alive(true);
            req.prepare_payload();
            auto& sock = beast::get_lowest_layer(c->s);
            sock.expires_after(timeout_);
            out.sent_ns = wall_ns();
            co_await http::async_write(c->s, req, use_awaitable);
            http::response_parser<http::string_body> p;
            p.body_limit(64u << 20);
            co_await http::async_read_header(c->s, c->buf, p, use_awaitable);
            out.recv_ns = wall_ns();
            co_await http::async_read(c->s, c->buf, p, use_awaitable);
            sock.expires_never();
            out.status = p.get().result_int();
            out.body = std::move(p.get().body());
            if (p.get().keep_alive()) {
                c->idle_since_ns = wall_ns();
                idle.push_back(std::move(c));
            }
            // A read refused for rate is tried again after a pause (0.25, 0.5, then 1 s). A refused write is
            // returned: it was not processed, and the caller decides.
            if (out.status == 429) ++rate_limited_;
            if (out.status == 429 && method == http::verb::get && limited < 3) {
                rate_wait_ms_ += 250 << limited;
                asio::steady_timer t(co_await asio::this_coro::executor, std::chrono::milliseconds(250 << limited++));
                co_await t.async_wait(use_awaitable);
                --attempt;
                continue;
            }
            co_return out;
        } catch (const std::exception& e) {
            out.status = 0;
            out.error = e.what();
        }
        if (!(method == http::verb::get && reused)) break;
    }
    co_return out;
}
