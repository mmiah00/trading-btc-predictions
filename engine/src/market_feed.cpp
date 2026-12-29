#include "market_feed.hpp"
#include "money.hpp"
#include "sync.hpp"
#include <algorithm>

using namespace std::chrono_literals;
namespace http = beast::http;

namespace {
// The first price where two sides of a book differ, e.g. "YES 0.4000: 5.00 here, 4.00 at Kalshi".
std::string first_difference(const Depth& ours, const Depth& theirs) {
    for (auto [name, a, b] : {std::tuple{"YES", &ours.yes, &theirs.yes}, std::tuple{"NO", &ours.no, &theirs.no}}) {
        std::map<int64_t, std::pair<int64_t, int64_t>> both;
        for (auto& [p, s] : *a) both[p].first = s;
        for (auto& [p, s] : *b) both[p].second = s;
        for (auto& [p, s] : both)
            if (s.first != s.second)
                return std::string(name) + " " + money::price_str(p) + ": " + money::count_str(s.first) + " here, " + money::count_str(s.second) +
                       " at Kalshi";
    }
    return "no difference";
}
}  // namespace

MarketFeed::MarketFeed(asio::io_context& io, asio::ssl::context& tls, Rest& rest, const Signer* signer, std::chrono::seconds horizon,
                       std::chrono::seconds list_every)
    : rest_(rest), horizon_(horizon), list_every_(list_every),
      socket_(io, tls, rest.venue(), signer,
              KalshiSocket::Handlers{
                  [this] {
                      say("connected to " + rest_.venue().ws_host + " (connection " + std::to_string(socket_.connections()) + ")");
                      send_all(state_.on_connected(socket_.connections(), wall_ns()));
                      flush_notes();
                  },
                  [this](int64_t ns, std::string msg) {
                      const uint64_t errors = state_.errors();
                      send_all(state_.on_message(ns, msg));
                      flush_notes();
                      for (auto& [ticker, seen] : watching_) {
                          auto d = state_.books().depth(ticker);
                          if (d && (seen.empty() || !(seen.back() == *d))) seen.push_back(std::move(*d));
                      }
                      if (state_.errors() > errors) socket_.reconnect("error from Kalshi");
                  },
                  [this](const std::string& why) {
                      state_.on_disconnected();
                      say("disconnected: " + why);
                  }}),
      list_timer_(io), tick_timer_(io) {}

void MarketFeed::send_all(std::vector<std::string> cmds) {
    for (auto& c : cmds) socket_.send(std::move(c));
}

void MarketFeed::flush_notes() {
    for (auto& n : state_.take_notes()) say(n);
}

asio::awaitable<bool> MarketFeed::refresh_markets() {
    const int64_t now_s = wall_ns() / 1'000'000'000;
    auto r = co_await rest_.call(http::verb::get, "/markets?series_ticker=KXBTCD&status=open&limit=1000&min_close_ts=" + std::to_string(now_s) +
                                                      "&max_close_ts=" + std::to_string(now_s + horizon_.count()));
    if (!http_ok(r)) {
        say("market list: HTTP " + std::to_string(r.status) + (r.error.empty() ? "" : " (" + r.error + ")"));
        co_return false;
    }
    ++lists_;
    send_all(state_.set_markets(r.body, wall_ns(), want));
    flush_notes();
    co_return true;
}

asio::awaitable<bool> MarketFeed::wait_trusted(std::chrono::milliseconds wait) {
    const int64_t deadline = wall_ns() + std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count();
    while (!state_.all_trusted() && wall_ns() < deadline && !stopping_) co_await sleep_for(20ms);
    co_return state_.all_trusted();
}

asio::awaitable<bool> MarketFeed::start(std::chrono::seconds wait) {
    if (started_) co_return state_.all_trusted();
    started_ = true;
    co_await refresh_markets();
    socket_.start();
    tasks_ += 2;
    asio::co_spawn(list_timer_.get_executor(), list_loop(), asio::detached);
    asio::co_spawn(tick_timer_.get_executor(), tick_loop(), asio::detached);
    co_return co_await wait_trusted(wait);
}

void MarketFeed::stop() {
    stopping_ = true;
    list_timer_.cancel();
    tick_timer_.cancel();
    socket_.stop();
}

asio::awaitable<void> MarketFeed::list_loop() {
    while (!stopping_) {
        // Every `list_every_`, and each second from 1 to 5 seconds after each hour, then at 10: an hourly event's markets
        // open on the hour (their open_time) as the one before closes, and Kalshi lists them as open a few seconds later
        // (3 seconds on December 29).
        const int64_t now_ms = wall_ns() / 1'000'000;
        const int64_t hour = now_ms / 3'600'000 * 3'600'000;
        int64_t next = now_ms + std::chrono::duration_cast<std::chrono::milliseconds>(list_every_).count();
        for (int64_t t : {hour + 1'000, hour + 2'000, hour + 3'000, hour + 4'000, hour + 5'000, hour + 10'000, hour + 3'601'000})
            if (t > now_ms) {
                next = std::min(next, t);
                break;
            }
        list_timer_.expires_after(std::chrono::milliseconds(next - now_ms));
        try {
            co_await list_timer_.async_wait(asio::use_awaitable);
        } catch (const std::exception&) {
        }
        if (stopping_) break;
        try {   // the loop must outlive any one failure, or new events would never be followed
            co_await refresh_markets();
        } catch (const std::exception& e) {
            say(std::string("market list failed: ") + e.what());
        }
    }
    --tasks_;
}

asio::awaitable<void> MarketFeed::tick_loop() {
    while (!stopping_) {
        tick_timer_.expires_after(1s);
        try {
            co_await tick_timer_.async_wait(asio::use_awaitable);
        } catch (const std::exception&) {
        }
        if (stopping_) break;
        if (socket_.connected()) send_all(state_.tick(wall_ns()));
        flush_notes();
    }
    --tasks_;
}

asio::awaitable<MarketFeed::BookCheck> MarketFeed::check_book(const std::string& ticker) {
    BookCheck c;
    c.ticker = ticker;
    auto& seen = watching_[ticker];
    seen.clear();
    if (auto d = state_.books().depth(ticker)) seen.push_back(std::move(*d));
    const int64_t sent = wall_ns();
    auto r = co_await rest_.call(http::verb::get, "/markets/" + ticker + "/orderbook?depth=0");
    auto done = [&](bool matched, std::string detail) {
        c.matched = matched;
        c.detail = std::move(detail);
        c.took_ms = (wall_ns() - sent) / 1'000'000;
        watching_.erase(ticker);
    };
    if (!http_ok(r)) {
        done(false, "HTTP " + std::to_string(r.status) + (r.error.empty() ? "" : " (" + r.error + ")"));
        co_return c;
    }
    const auto theirs = parse_rest_book(r.body);
    if (!theirs) {
        done(false, "Kalshi's reply was not a book: " + r.body.substr(0, 200));
        co_return c;
    }
    const int64_t deadline = r.recv_ns + 2'000'000'000;
    size_t looked = 0;
    for (;;) {
        auto& states = watching_[ticker];
        for (; looked < states.size(); ++looked)
            if (states[looked] == *theirs) {
                const size_t levels = theirs->yes.size() + theirs->no.size();
                done(true, std::to_string(levels) + " levels" + (looked ? ", after " + std::to_string(looked) + " change(s)" : ""));
                co_return c;
            }
        if (wall_ns() >= deadline || stopping_) break;
        co_await sleep_for(20ms);
    }
    auto now = state_.books().depth(ticker);
    done(false, now ? first_difference(*now, *theirs) : "the feed's book is not trusted");
    co_return c;
}
