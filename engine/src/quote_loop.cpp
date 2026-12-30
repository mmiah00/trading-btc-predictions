#include "quote_loop.hpp"
#include "kalshi_json.hpp"
#include "money.hpp"
#include "sync.hpp"
#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace http = beast::http;
using namespace std::chrono_literals;

namespace {
int64_t now_ms() { return wall_ns() / 1'000'000; }
std::string took(const HttpReply& r) { return std::to_string((r.recv_ns - r.sent_ns) / 1'000'000) + " ms"; }
std::string reply_text(const HttpReply& r) {
    if (!r.status) return "no reply (" + r.error + ")";
    std::string b = r.body.substr(0, 200);
    std::replace(b.begin(), b.end(), '\n', ' ');
    return "HTTP " + std::to_string(r.status) + (b.empty() ? "" : " " + b);
}
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
}  // namespace

QuoteLoop::QuoteLoop(asio::io_context& io, Rest& rest, Ledger& ledger, Account& account, Quoter quoter, RiskGate gate,
                     const std::string& log_path)
    : io_(io), rest_(rest), ledger_(ledger), account_(account), quoter_(std::move(quoter)), gate_(std::move(gate)), timer_(io) {
    file_ = std::fopen(log_path.c_str(), "a");
    if (!file_) throw std::runtime_error("cannot open the quote log " + log_path);
    if (std::ftell(file_) == 0) write(kQuoteLogHeader);
}

QuoteLoop::~QuoteLoop() {
    if (file_) std::fclose(file_);
}

void QuoteLoop::write(const std::string& line) {
    std::fputs(line.c_str(), file_);
    std::fflush(file_);
}

void QuoteLoop::start() {
    ++tasks_;
    asio::co_spawn(io_, status_loop(), asio::detached);
}

asio::awaitable<void> QuoteLoop::status_loop() {
    while (!stopping_) {
        const std::optional<bool> t = co_await trading_active(rest_);
        if (t) {
            if (!trading_ || *trading_ != *t) say(std::string("exchange status: trading ") + (*t ? "active" : "NOT active"));
            trading_ = t;
            trading_ms_ = now_ms();
        } else if (trading_) {
            say("exchange status could not be read");
        }
        timer_.expires_after(30s);
        try {
            co_await timer_.async_wait(asio::use_awaitable);
        } catch (const std::exception&) {
        }
    }
    --tasks_;
}

void QuoteLoop::tick(const Snapshot& s, bool feed_connected) {
    if (stopping_) return;
    const int64_t now = s.at_ms;
    for (const QuoteNote& n : quoter_.notes(s, ledger_.orders(), now)) {
        write(quote_log_line(n));
        say(n.what + " " + n.cid + " on " + n.ticker + (n.detail.empty() ? "" : " (" + n.detail + ")"));
    }
    if (busy_) return;
    const QuoteGate g{account_.ready(), feed_connected, trading_.value_or(false) && now - trading_ms_ < 90'000};
    const QuoteAction a = quoter_.decide(s, ledger_.orders(), g, now);

    std::string st = a.kind != QuoteAction::None ? std::string(action_name(a.kind)) + " " + a.cid
                   : a.why.empty() ? "resting " + a.cid + " on " + a.ticker + " at " + money::price_str(a.price_e4)
                                   : "not quoting: " + a.why;
    if ((st != state_ && now - state_logged_ms_ >= 15'000) || now / 60'000 != state_logged_ms_ / 60'000) {
        if (a.kind == QuoteAction::None) say(st);
        state_logged_ms_ = now;
    }
    state_ = st;
    if (a.kind == QuoteAction::None) return;

    busy_ = true;
    asio::co_spawn(io_, run(a, quote_log_head(now, s, a)), asio::detached);
}

asio::awaitable<void> QuoteLoop::run(QuoteAction a, std::string head) {
    std::string outcome;
    try {
        if (a.kind == QuoteAction::Place) outcome = co_await place(a);
        else if (a.kind == QuoteAction::Cancel) outcome = co_await cancel(a);
        else outcome = co_await renew(a);
    } catch (const std::exception& e) {
        outcome = std::string("failed: ") + e.what();
    }
    write(head + quote_log_tail(a, outcome));
    say(std::string(action_name(a.kind)) + " " + a.cid + " on " + a.ticker + " at " + money::price_str(a.price_e4) +
        (a.why.empty() ? "" : " (" + a.why + ")") + ": " + outcome);
    busy_ = false;
}

asio::awaitable<std::string> QuoteLoop::place(const QuoteAction& a) {
    const Intent& i = a.intent;
    const std::optional<int64_t> cash = account_.cash_cents();
    if (!cash) {
        quoter_.hold(i.event, now_ms() + 10'000, "cash on the shard unknown");
        co_return "not sent: cash on the shard unknown";
    }
    const Verdict v = gate_.check(i, ledger_.orders(), 0, *cash);
    if (!v.ok) {
        quoter_.hold(i.event, now_ms() + 60'000, "risk check refused: " + v.why);
        co_return "not sent: the risk check refused it (" + v.why + ")";
    }
    const std::optional<std::string> group = co_await account_.group_for(i.event);
    if (!group) {
        quoter_.hold(i.event, now_ms() + 30'000, "no order group for this event");
        co_return "not sent: no order group for this event";
    }
    if (stopping_) co_return "not sent: stopping";

    ledger_.add(i, wall_ns());
    ledger_.sent(i.client_id, wall_ns());
    const HttpReply r = co_await rest_.call(http::verb::post, "/portfolio/events/orders", create_order_body(i, *group));
    const Reply rep = classify(r.status, r.body);
    const std::string code = (rep.code.empty() ? "HTTP " + std::to_string(r.status) : rep.code) + (rep.detail.empty() ? "" : ": " + rep.detail);
    switch (rep.kind) {
        case Reply::Accepted:
            if (const auto c = parse_created(r.body)) ledger_.created(i.client_id, c->order_id, c->fill_e2, c->remaining_e2, wall_ns());
            else ledger_.unknown(i.client_id, wall_ns());
            co_return "accepted in " + took(r);
        case Reply::Unknown: {
            ledger_.unknown(i.client_id, wall_ns());
            for (int k = 0; k < 3 && ledger_.orders().find(i.client_id)->state == State::Unknown; ++k) {
                co_await sleep_for(1s);
                try {
                    co_await refresh(rest_, ledger_, i.client_id);
                } catch (const std::exception&) {
                }
            }
            co_return "no clear answer (" + reply_text(r) + "); looked up: " + state_name(ledger_.orders().find(i.client_id)->state);
        }
        case Reply::RateLimited:
            ledger_.rejected(i.client_id, code, wall_ns());
            quoter_.hold(i.event, now_ms() + 5'000, "rate limited");
            co_return "rate limited";
        case Reply::Paused:
            ledger_.rejected(i.client_id, code, wall_ns());
            quoter_.hold(i.event, now_ms() + 60'000, "trading paused");
            co_return "refused: trading paused";
        default:
            ledger_.rejected(i.client_id, code, wall_ns());
            co_return "rejected: " + code;
    }
}

asio::awaitable<std::string> QuoteLoop::cancel(const QuoteAction& a) {
    const Order* o = ledger_.orders().find(a.cid);
    if (!o || terminal(o->state) || o->order_id.empty()) co_return "nothing to cancel";
    const std::string oid = o->order_id, ticker = o->intent.ticker;
    if (o->state == State::Resting || o->state == State::Partial) ledger_.cancel_sent(a.cid, wall_ns());
    const HttpReply r = co_await cancel_order(rest_, oid, ticker);
    std::string out = (http_ok(r) ? "HTTP " + std::to_string(r.status) : reply_text(r)) + " in " + took(r);
    // The private feed usually reports the cancel within milliseconds; if it hasn't, ask.
    for (int k = 0; k < 3; ++k) {
        co_await sleep_for(k ? 1000ms : 300ms);
        o = ledger_.orders().find(a.cid);
        if (!o || terminal(o->state)) break;
        try {
            co_await refresh(rest_, ledger_, a.cid);
        } catch (const std::exception&) {
        }
    }
    o = ledger_.orders().find(a.cid);
    co_return out + "; now " + (o ? state_name(o->state) : "forgotten");
}

asio::awaitable<std::string> QuoteLoop::renew(const QuoteAction& a) {
    const Order* o = ledger_.orders().find(a.cid);
    if (!o || o->state != State::Resting || o->order_id.empty()) co_return "nothing to renew";
    const Order copy = *o;
    const HttpReply r = co_await amend_expiry(rest_, copy, a.expire_s);
    if (http_ok(r)) {
        const auto am = parse_amended(r.body);
        if (am && am->order_id != copy.order_id) {
            // The journal follows orders by their ID and can't follow a new one: stop everything.
            co_await account_.kill("an amend gave order " + a.cid + " a new ID (" + am->order_id + ")");
            co_return "Kalshi gave the order a new ID; kill switch run";
        }
        quoter_.renewed(a.cid, a.expire_s);
        co_return "renewed in " + took(r) + (am ? "" : " (reply unreadable)");
    }
    if (lower(reply_code(r.body)) == "amend_order_no_op") {   // an earlier renewal got through unanswered
        quoter_.renewed(a.cid, a.expire_s);
        co_return "already renewed";
    }
    quoter_.renew_failed(a.cid, now_ms());
    if (r.status == 0 || r.status == 404) {
        try {
            co_await refresh(rest_, ledger_, a.cid);
        } catch (const std::exception&) {
        }
    }
    co_return "not renewed: " + reply_text(r);
}

asio::awaitable<bool> QuoteLoop::stop() {
    stopping_ = true;
    timer_.cancel();
    while (busy_) co_await sleep_for(20ms);
    const CancelAll c = co_await cancel_all(rest_, ledger_);
    say("stopping: cancel-all HTTP " + std::to_string(c.http_status) + " in " + std::to_string(c.took_ms) + " ms, " +
        std::to_string(c.left) + " orders left resting");
    while (tasks_) co_await sleep_for(20ms);
    co_return c.left == 0;
}
