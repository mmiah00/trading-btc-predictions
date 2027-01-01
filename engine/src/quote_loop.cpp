#include "quote_loop.hpp"
#include "kalshi_json.hpp"
#include "money.hpp"
#include "sync.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <map>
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
std::string usd(int64_t c) {
    char b[32];
    std::snprintf(b, sizeof b, "$%lld.%02lld", (long long)(c / 100), (long long)(c % 100));
    return b;
}
// A quote-log line about a strategy rather than one of its orders: its prefix goes where an order's client ID would.
QuoteNote strategy_note(int64_t ms, const std::string& prefix, const std::string& event, const std::string& what, const std::string& detail) {
    QuoteNote n;
    n.ms = ms;
    n.event = event;
    n.cid = prefix;
    n.what = what;
    n.price_e4 = -1;
    n.p1 = n.center = std::numeric_limits<double>::quiet_NaN();
    n.detail = detail;
    return n;
}
}  // namespace

QuoteLoop::QuoteLoop(asio::io_context& io, Rest& rest, Ledger& ledger, Account& account, std::vector<Quoter> quoters, RiskGate gate,
                     const std::string& log_path, StopSettings stops)
    : io_(io), rest_(rest), ledger_(ledger), account_(account), gate_(std::move(gate)), timer_(io), results_timer_(io) {
    if (quoters.empty()) throw std::invalid_argument("no strategy to quote");
    for (Quoter& q : quoters) {
        for (const Lane& l : lanes_)
            if (l.prefix() == q.settings().prefix) throw std::invalid_argument("two strategies with the prefix " + l.prefix());
        StopSettings st = stops;
        st.strategy = q.settings().prefix;
        lanes_.push_back(Lane{std::move(q), st});
    }
    {
        // A log written by an engine with other columns can't take these lines: it needs a file of its own.
        std::ifstream in(log_path);
        std::string first;
        if (in && std::getline(in, first) && first + "\n" != kQuoteLogHeader)
            throw std::runtime_error("the quote log " + log_path + " has other columns (an older engine's); give another --quote-log");
    }
    file_ = std::fopen(log_path.c_str(), "a");
    if (!file_) throw std::runtime_error("cannot open the quote log " + log_path);
    if (std::ftell(file_) == 0) write(kQuoteLogHeader);
    ledger_.keep_until_result(true);   // the stops must see every filled event's result
    // The risk gate's daily stop counts today's results recorded before a restart, every strategy's, in the order they
    // settled.
    const int64_t now_s = now_ms() / 1000;
    std::vector<std::pair<int64_t, int64_t>> today;   // close, cents
    for (const auto& [event, by] : ledger_.results())
        for (const auto& [strategy, r] : by)
            if (ny_day(r.close_s) == ny_day(now_s)) today.push_back({r.close_s, r.pnl_e6 / 10'000});
    std::sort(today.begin(), today.end());
    for (const auto& [close, c] : today) gate_.realized(c, close);
}

const QuoteLoop::Lane* QuoteLoop::lane(const std::string& strategy) const {
    for (const Lane& l : lanes_)
        if (l.prefix() == strategy) return &l;
    return nullptr;
}

bool QuoteLoop::busy() const {
    if (killing_) return true;
    for (const Lane& l : lanes_)
        if (l.busy) return true;
    return false;
}

void QuoteLoop::taken(const Lane& l, const std::string& event, QuoteGate& g) const {
    const std::vector<std::string>& others = l.quoter.settings().give_way_to;
    if (others.empty()) return;
    for (const std::string& p : others) {
        const Lane* o = lane(p);
        g.taken_by += (g.taken_by.empty() ? "" : " or ") + (o ? o->name() : p);
        if (o && !o->placing.empty()) g.taken.insert(o->placing);
    }
    for (const auto& [cid, o] : ledger_.orders().all()) {
        if (o.intent.event != event || (terminal(o.state) && o.filled_e2 <= 0)) continue;
        if (std::find(others.begin(), others.end(), strategy_of(cid)) != others.end()) g.taken.insert(o.intent.ticker);
    }
}

QuoteLoop::~QuoteLoop() {
    if (file_) std::fclose(file_);
}

void QuoteLoop::write(const std::string& line) {
    std::fputs(line.c_str(), file_);
    std::fflush(file_);
}

void QuoteLoop::start() {
    if (const std::optional<int64_t> b = ledger_.basis_cents()) apply_basis(*b, "the test's starting balance, from the journal");
    tasks_ += 2;
    asio::co_spawn(io_, status_loop(), asio::detached);
    asio::co_spawn(io_, results_loop(), asio::detached);
}

asio::awaitable<void> QuoteLoop::results_loop() {
    while (!stopping_) {
        try {
            for (const auto& [event, close] : unresolved(ledger_.orders(), ledger_.results(), now_ms() / 1000)) {
                if (stopping_) break;
                co_await resolve(event);
            }
        } catch (const std::exception& e) {
            say(std::string("results could not be looked up: ") + e.what());
        }
        results_timer_.expires_after(20s);
        try {
            co_await results_timer_.async_wait(asio::use_awaitable);
        } catch (const std::exception&) {
        }
    }
    --tasks_;
}

asio::awaitable<void> QuoteLoop::resolve(const std::string& event) {
    // Wait until nothing on the event can still change: every order ended.
    for (const auto& [cid, o] : ledger_.orders().all())
        if (o.intent.event == event && !terminal(o.state)) co_return;
    std::map<std::string, bool> won;
    for (const std::string& ticker : filled_tickers(ledger_.orders(), event)) {
        const std::optional<MarketResult> m = co_await market_result(rest_, ticker);
        const std::optional<bool> w = m ? yes_won(*m) : std::nullopt;
        if (!w) co_return;   // not determined yet, or unreadable: next time
        won[ticker] = *w;
    }
    // Every strategy's result on the event, recorded together with nothing awaited between them, so the journal's
    // total for the event is whole whenever the cash check compares it with Kalshi's settlement.
    for (const std::string& strategy : filled_strategies(ledger_.orders(), event)) {
        if (has_result(ledger_.results(), event, strategy)) continue;   // recorded meanwhile
        const std::optional<EventResult> r = event_result(ledger_.orders(), event, won, strategy);
        if (!r) continue;
        ledger_.result(event, strategy, *r, wall_ns());
        gate_.realized(r->pnl_e6 / 10'000, r->close_s);
        const Lane* l = lane(strategy);
        StopSettings ss = l ? l->stop_set : StopSettings{};
        ss.strategy = strategy;
        const StopState st = stop_state(ledger_.results(), {}, now_ms() / 1000, ss);
        const std::string name = l ? l->name() : strategy;
        const std::string summary = signed_dollars(r->pnl_e6) + "; today " + signed_dollars(st.day_e6) + ", in total " + signed_dollars(st.total_e6);
        QuoteNote n = strategy_note(now_ms(), strategy, event, "result", summary + " (" + r->detail + ")");
        for (const auto& [cid, o] : ledger_.orders().all())   // a market the strategy filled on
            if (o.intent.event == event && o.filled_e2 > 0 && strategy_of(cid) == strategy) {
                n.ticker = o.intent.ticker;
                break;
            }
        write(quote_log_line(n));
        say(name + ": result of " + event + ": " + summary + " (" + r->detail + ")");   // the stops are checked at the next tick
    }
}

void QuoteLoop::apply_basis(int64_t cents, const std::string& how) {
    gate_.set_basis(cents);
    // The order group's limit: for each strategy, as many contracts as its event share buys at the lowest price its
    // rule pays, so its one order in the event never triggers the group; with two strategies in one event, their sum.
    // Anything beyond what the event's orders can take triggers it.
    int64_t limit = 0;
    for (Lane& l : lanes_) {
        l.stop_set.basis_e6 = cents * 10'000;
        l.stop_known = false;   // checked and logged again at the next tick
        const QuoteSettings& qs = l.quoter.settings();
        limit += std::max<int64_t>(1, contracts_within(gate_.event_loss_cents(), lowest_pay_e4(qs.rule), qs.max_contracts));
    }
    account_.group_limit = limit;
    const StopSettings& ss = lanes_.front().stop_set;
    const std::string groups = "order groups of " + std::to_string(limit) + (limit == 1 ? " contract" : " contracts");
    if (lanes_.size() == 1) {
        say("sizing from " + usd(cents) + " (" + how + "): at most " + usd(gate_.event_loss_cents()) + " at risk on one event and " +
            usd(gate_.open_risk_cents()) + " at once; the daily pause at " + usd(ss.day_pause_e6() / 10'000) + ", the total stop at " +
            usd(ss.total_stop_e6() / 10'000) + ", the bad-day halt at " + usd(gate_.daily_stop_cents()) + "; " + groups);
    } else {
        say("sizing from " + usd(cents) + " (" + how + "): at most " + usd(gate_.event_loss_cents()) + " at risk on one event for each strategy, " +
            usd(gate_.account_event_loss_cents()) + " for the account, and " + usd(gate_.open_risk_cents()) + " at once; each strategy's daily pause at " +
            usd(ss.day_pause_e6() / 10'000) + " and total stop at " + usd(ss.total_stop_e6() / 10'000) + " of its own results; the bad-day halt at " +
            usd(gate_.daily_stop_cents()) + "; " + groups);
    }
}

void QuoteLoop::check_stops(Lane& l, int64_t now) {
    if (l.stop_set.basis_e6 <= 0) {
        l.stop = StopState{};
        l.stop.why = "waiting for the account's balance, which the orders and loss stops are sized from";
        return;
    }
    if (l.stop_known && ledger_.result_count() == l.stop_results && now - l.stop_checked_ms < 1000) return;
    const StopState st = stop_state(ledger_.results(), unresolved(ledger_.orders(), ledger_.results(), now / 1000, l.prefix()), now / 1000, l.stop_set);
    if (!l.stop_known || st.why != l.stop.why) {
        const std::string line = st.why.empty() ? "loss stops clear: today " + signed_dollars(st.day_e6) + ", in total " + signed_dollars(st.total_e6)
                                                : "LOSS STOP: " + st.why;
        say(l.name() + ": " + line);
        if (l.stop_known || !st.why.empty())   // the quote log gets every change, not the all-clear at the start
            write(quote_log_line(strategy_note(now, l.prefix(), "", st.stopped ? "stop" : st.paused ? "pause" : st.why.empty() ? "resume" : "wait",
                                               l.name() + ": " + line)));
    }
    l.stop = st;
    l.stop_known = true;
    l.stop_results = ledger_.result_count();
    l.stop_checked_ms = now;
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
    for (Lane& l : lanes_)
        for (const QuoteNote& n : l.quoter.notes(s, ledger_.orders(), now)) {
            write(quote_log_line(n));
            say(l.name() + ": " + n.what + " " + n.cid + " on " + n.ticker + (n.detail.empty() ? "" : " (" + n.detail + ")"));
        }
    if (gate_.basis_cents() <= 0 && account_.ready()) {
        // The test's first start: its balance becomes the basis, for as long as the journal lasts.
        if (const std::optional<int64_t> cash = account_.cash_cents()) {
            const int64_t b = *cash + ledger_.orders().total_risk_cents();
            ledger_.basis(b, "the balance at the test's first start: cash on the shard plus what open orders put at risk", wall_ns());
            apply_basis(b, "the balance at the test's first start, now in the journal");
        }
    }
    for (Lane& l : lanes_) check_stops(l, now);
    if (killing_) return;
    if (!killed_ && std::all_of(lanes_.begin(), lanes_.end(), [](const Lane& l) { return l.stop.stopped; })) {
        // Every strategy at its total stop: everything on the account canceled, and the account halted until the engine
        // restarts. Requests in flight end first.
        if (busy()) return;
        killed_ = killing_ = true;
        std::string why;
        for (const Lane& l : lanes_) why += (why.empty() ? "" : "; ") + l.name() + "'s total loss stop (" + signed_dollars(l.stop.total_e6) + " realized)";
        asio::co_spawn(io_, total_stop(why), asio::detached);
        return;
    }
    const bool trading = trading_.value_or(false) && now - trading_ms_ < 90'000;
    for (size_t k = 0; k < lanes_.size(); ++k) {
        Lane& l = lanes_[k];
        if (l.busy) continue;
        QuoteGate g{account_.ready(), feed_connected, trading, l.stop.why, gate_.event_loss_cents()};
        taken(l, s.event, g);
        const QuoteAction a = l.quoter.decide(s, ledger_.orders(), g, now);

        std::string st = a.kind != QuoteAction::None ? std::string(action_name(a.kind)) + " " + a.cid
                       : a.why.empty() ? "resting " + a.cid + " on " + a.ticker + " at " + money::price_str(a.price_e4)
                                       : "not quoting: " + a.why;
        if ((st != l.state && now - l.state_logged_ms >= 15'000) || now / 60'000 != l.state_logged_ms / 60'000) {
            if (a.kind == QuoteAction::None) say(l.name() + ": " + st);
            l.state_logged_ms = now;
        }
        l.state = st;
        if (a.kind == QuoteAction::None) continue;

        l.busy = true;
        if (a.kind == QuoteAction::Place) l.placing = a.ticker;
        asio::co_spawn(io_, run(k, a, quote_log_head(now, s, a)), asio::detached);
    }
}

asio::awaitable<void> QuoteLoop::run(size_t k, QuoteAction a, std::string head) {
    Lane& l = lanes_[k];
    std::string outcome;
    try {
        if (a.kind == QuoteAction::Place) outcome = co_await place(l, a);
        else if (a.kind == QuoteAction::Cancel) outcome = co_await cancel(a);
        else outcome = co_await renew(l, a);
    } catch (const std::exception& e) {
        outcome = std::string("failed: ") + e.what();
    }
    write(head + quote_log_tail(a, outcome));
    say(l.name() + ": " + action_name(a.kind) + " " + a.cid + " on " + a.ticker + " at " + money::price_str(a.price_e4) +
        (a.why.empty() ? "" : " (" + a.why + ")") + ": " + outcome);
    l.placing.clear();
    l.busy = false;
}

asio::awaitable<std::string> QuoteLoop::place(Lane& l, const QuoteAction& a) {
    const Intent& i = a.intent;
    // The order group first: from the risk check to the journal nothing is awaited, so another strategy's order can't
    // come between them unseen.
    const std::optional<std::string> group = co_await account_.group_for(i.event);
    if (!group) {
        l.quoter.hold(i.event, now_ms() + 30'000, "no order group for this event");
        co_return "not sent: no order group for this event";
    }
    if (stopping_) co_return "not sent: stopping";
    const std::optional<int64_t> cash = account_.cash_cents();
    if (!cash) {
        l.quoter.hold(i.event, now_ms() + 10'000, "cash on the shard unknown");
        co_return "not sent: cash on the shard unknown";
    }
    const Verdict v = gate_.check(i, ledger_.orders(), 0, *cash);
    if (!v.ok) {
        l.quoter.hold(i.event, now_ms() + 60'000, "risk check refused: " + v.why);
        co_return "not sent: the risk check refused it (" + v.why + ")";
    }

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
            l.quoter.hold(i.event, now_ms() + 5'000, "rate limited");
            co_return "rate limited";
        case Reply::Paused:
            ledger_.rejected(i.client_id, code, wall_ns());
            l.quoter.hold(i.event, now_ms() + 60'000, "trading paused");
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

asio::awaitable<std::string> QuoteLoop::renew(Lane& l, const QuoteAction& a) {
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
        l.quoter.renewed(a.cid, a.expire_s);
        co_return "renewed in " + took(r) + (am ? "" : " (reply unreadable)");
    }
    if (lower(reply_code(r.body)) == "amend_order_no_op") {   // an earlier renewal got through unanswered
        l.quoter.renewed(a.cid, a.expire_s);
        co_return "already renewed";
    }
    l.quoter.renew_failed(a.cid, now_ms());
    if (r.status == 0 || r.status == 404) {
        try {
            co_await refresh(rest_, ledger_, a.cid);
        } catch (const std::exception&) {
        }
    }
    co_return "not renewed: " + reply_text(r);
}

asio::awaitable<void> QuoteLoop::total_stop(std::string why) {
    try {
        const CancelAll c = co_await account_.kill(why);
        say("kill switch run for the total loss stop: " + std::to_string(c.left) + " orders left resting");
    } catch (const std::exception& e) {
        say(std::string("THE KILL SWITCH FAILED: ") + e.what());
    }
    killing_ = false;
}

asio::awaitable<bool> QuoteLoop::stop() {
    stopping_ = true;
    timer_.cancel();
    results_timer_.cancel();
    while (busy()) co_await sleep_for(20ms);
    const CancelAll c = co_await cancel_all(rest_, ledger_);
    say("stopping: cancel-all HTTP " + std::to_string(c.http_status) + " in " + std::to_string(c.took_ms) + " ms, " +
        std::to_string(c.left) + " orders left resting");
    while (tasks_) co_await sleep_for(20ms);
    co_return c.left == 0;
}
