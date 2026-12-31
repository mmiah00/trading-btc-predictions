#include "account.hpp"
#include "money.hpp"
#include "schedule.hpp"
#include <algorithm>

using namespace std::chrono_literals;

namespace {
std::string kill_summary(const CancelAll& c) {
    return "cancel-all HTTP " + std::to_string(c.http_status) + " in " + std::to_string(c.took_ms) + " ms, " +
           std::to_string(c.groups_triggered) + " order groups triggered, " + std::to_string(c.left) + " orders left resting" +
           (c.group_error.empty() ? "" : " (" + c.group_error + ")");
}
}  // namespace

Account::Account(asio::io_context& io, asio::ssl::context& tls, Rest& rest, const Signer* signer, Ledger& ledger, int64_t shard,
                 std::chrono::seconds every)
    : io_(io), rest_(rest), ledger_(ledger), shard_(shard), every_(every), state_(ledger),
      socket_(io, tls, rest.venue(), signer,
              KalshiSocket::Handlers{
                  [this] {
                      checked_ = false;
                      say("connected to " + rest_.venue().ws_host);
                      for (auto& c : AccountState::subscribe_commands()) socket_.send(c);
                  },
                  [this](int64_t ns, std::string msg) {
                      const std::string line = state_.on_message(msg, ns);
                      if (!line.empty()) say(line);
                      // Once subscribed again after a connect, or after missed group updates, check with REST.
                      if (started_ && !stopping_ && state_.subscribed() && (!checked_ || state_.group_gap()) && !checking_) spawn_check();
                  },
                  [this](const std::string& why) {
                      state_.on_disconnect();
                      checked_ = false;
                      say("disconnected: " + why);
                  }}),
      timer_(io) {}

bool Account::ready() const {
    return socket_.connected() && state_.subscribed() && checked_ && problems_.empty() && state_.foreign().empty() &&
           state_.triggers().empty() && halted_.empty();
}

void Account::spawn_check() {
    if (check_pending_) return;
    check_pending_ = true;
    ++tasks_;
    asio::co_spawn(
        io_,
        [this]() -> asio::awaitable<void> {
            check_pending_ = false;
            co_await check(false);
            --tasks_;
        },
        asio::detached);
}

void Account::stop() {
    stopping_ = true;
    timer_.cancel();
    socket_.stop();
}

asio::awaitable<bool> Account::start(bool cancel_resting, std::chrono::seconds wait) {
    if (cancel_resting) {
        const CancelAll c = co_await cancel_all(rest_, ledger_);
        say("kill switch: " + kill_summary(c));
        if (c.left) {
            problems_ = {std::to_string(c.left) + " orders still resting after the kill switch"};
            co_return false;
        }
        try {
            if (const int n = co_await delete_all_groups(rest_)) say("deleted " + std::to_string(n) + " old order groups");
        } catch (const std::exception& e) {
            problems_ = {std::string("old order groups could not be deleted: ") + e.what()};
            say(problems_[0]);
            co_return false;
        }
    }
    socket_.start();
    const int64_t deadline = wall_ns() + std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count();
    while (!state_.subscribed() && wall_ns() < deadline) co_await sleep_for(100ms);
    if (!state_.subscribed()) {
        problems_ = {"not subscribed to the private channels after " + std::to_string(wait.count()) + " s" +
                     (state_.last_error().empty() ? "" : " (" + state_.last_error() + ")")};
        say(problems_[0]);
        co_return false;
    }
    started_ = true;
    const bool ok = co_await check(true);
    ++tasks_;
    asio::co_spawn(io_, keep_checking(), asio::detached);
    co_return ok && ready();
}

asio::awaitable<std::optional<std::string>> Account::group_for(const std::string& event) {
    while (making_.count(event)) co_await sleep_for(20ms);
    if (!halted_.empty() || !state_.triggers().empty()) co_return std::nullopt;
    if (const GroupInfo* g = state_.group_for(event)) {
        if (g->triggered) co_return std::nullopt;
        co_return g->id;
    }
    making_.insert(event);
    const HttpReply r = co_await create_group(rest_, group_limit, shard_);
    making_.erase(event);
    const std::string id = http_ok(r) ? parse_order_group_created(r.body) : "";
    if (id.empty()) {
        say("order group for " + event + " not made: HTTP " + std::to_string(r.status) + " " + r.body.substr(0, 200));
        co_return std::nullopt;
    }
    state_.add_group(event, OrderGroup{id, group_limit * 100, shard_, false, {}});
    say("order group " + id + " made for " + event + ", limit " + std::to_string(group_limit) + " contracts, in " +
        std::to_string((r.recv_ns - r.sent_ns) / 1'000'000) + " ms");
    co_return id;
}

asio::awaitable<CancelAll> Account::kill(const std::string& why) {
    halted_ = why;
    say("KILL SWITCH: " + why);
    const CancelAll c = co_await cancel_all(rest_, ledger_);
    say("kill switch: " + kill_summary(c));
    co_return c;
}

asio::awaitable<bool> Account::check() { co_return co_await check(false); }

asio::awaitable<bool> Account::check(bool definitive) {
    if (checking_) co_return problems_.empty();
    checking_ = true;
    const int connection = socket_.connections();
    const bool subscribed = state_.subscribed();
    const int64_t now_s = wall_ns() / 1'000'000'000;
    std::vector<std::string> now;
    try {
        for (auto& cid : co_await sync_orders(rest_, ledger_)) now.push_back("order " + cid + ": Kalshi's report did not fit our record");
        state_.set_positions(co_await positions_at_kalshi(rest_));
        state_.set_groups(co_await list_groups(rest_));
        cash_ = co_await shard_cash(rest_, shard_);
        for (auto& d : state_.compare(now_s)) now.push_back(d);
        if (!cash_) now.push_back("cash on shard " + std::to_string(shard_) + " could not be read");
        co_await delete_settled_groups(now_s);
        if (reconcile_cash && cash_problem_.empty()) co_await check_cash(definitive);
    } catch (const std::exception& e) {
        now.push_back(std::string("Kalshi's records could not be read: ") + e.what());
    }
    // Outside the start, only what shows twice in a row counts.
    std::vector<std::string> counted;
    if (definitive) counted = now;
    else
        for (auto& d : now)
            if (std::find(previous_.begin(), previous_.end(), d) != previous_.end()) counted.push_back(d);
    previous_ = now;
    for (auto& f : state_.foreign()) counted.push_back("not the engine's: " + f);
    for (auto& t : state_.triggers()) counted.push_back(t + " (stays until the engine restarts)");
    if (!halted_.empty()) counted.push_back("halted by the kill switch: " + halted_);
    if (!cash_problem_.empty()) counted.push_back("cash: " + cash_problem_ + " (stays until the engine restarts)");
    problems_ = counted;
    checked_ = subscribed && socket_.connected() && socket_.connections() == connection;
    ++checks_;
    checking_ = false;
    if (problems_.empty())
        say(std::string("check: the journal agrees with Kalshi") + (now.empty() ? "" : " (a difference seen once; watching it)") +
            (cash_ ? "; cash on shard " + std::to_string(shard_) + ": $" + money::format(*cash_, 2) : ""));
    else
        for (auto& p : problems_) say("check: " + p);
    // A reconnect during the check: check again once subscribed (the message handler does when it can).
    if (started_ && !stopping_ && !checked_ && state_.subscribed()) spawn_check();
    co_return problems_.empty();
}

// Groups of events that settled more than 10 minutes ago. Deleting one cancels its orders, of which there should be
// none by then.
asio::awaitable<void> Account::delete_settled_groups(int64_t now_s) {
    std::vector<GroupInfo> old;
    for (const auto& [event, g] : state_.groups()) {
        const int64_t close = event_close_s(event);
        if (close && close + 600 < now_s) old.push_back(g);
    }
    for (const auto& g : old) {
        const HttpReply r = co_await delete_group(rest_, g.id, g.exchange_index);
        if (http_ok(r) || r.status == 404) {
            state_.forget_group(g.id);
            say("order group " + g.id + " for " + g.event + " deleted (settled)");
        }
    }
}

asio::awaitable<void> Account::check_cash(bool definitive) {
    const int64_t now_ms = wall_ns() / 1'000'000;
    if (!definitive && !(cash_retry_ms_ && now_ms >= cash_retry_ms_) && now_ms - cash_checked_ms_ < 55 * 60'000) co_return;
    // Only with nothing on the book, so no cash is held back for orders.
    for (const auto& [cid, o] : ledger_.orders().all())
        if (!terminal(o.state)) co_return;
    if (!(co_await resting_at_kalshi(rest_)).empty()) co_return;
    const std::optional<int64_t> cash = co_await shard_cash_e6(rest_, shard_);
    if (!cash) co_return;   // the check's own "cash could not be read" covers it
    const int64_t at = wall_ns() / 1'000'000;
    const auto base = ledger_.cash_base(shard_);
    std::optional<CashCheck> c;
    std::optional<CashBase> b;
    if (base) {
        b = CashBase{base->first, base->second};
        const auto fills = co_await fills_since(rest_, b->ms);
        const auto settled = co_await settlements_since(rest_, b->ms);
        const auto moved = co_await transfers_since(rest_, b->ms);
        c = ::reconcile_cash(*b, at, *cash, shard_, fills, settled, moved, ledger_.results());
    }
    cash_checked_ms_ = now_ms;
    if (!c || (definitive && accept_cash)) {
        const std::string why = c ? "accepted by the owner" : "first reading";
        ledger_.cash(shard_, at, *cash, why, wall_ns());
        say("cash check: " + why + ", " + dollars4(*cash) + " on shard " + std::to_string(shard_) +
            (c ? " (" + cash_summary(*c, *b, shard_) + (c->ok() ? "" : "; " + c->problems.front()) + ")" : ""));
        cash_retry_ms_ = 0;
        co_return;
    }
    if (c->ok()) {
        ledger_.cash(shard_, at, *cash, "explained", wall_ns());
        say("cash check: " + cash_summary(*c, *b, shard_));
        cash_retry_ms_ = 0;
        co_return;
    }
    say("cash check: " + cash_summary(*c, *b, shard_));
    for (const auto& p : c->problems) say("cash check: " + p);
    if (definitive || cash_retry_ms_) {
        cash_problem_ = c->problems.front() + (c->problems.size() > 1 ? " (and " + std::to_string(c->problems.size() - 1) + " more)" : "");
    } else {
        cash_retry_ms_ = now_ms + 120'000;   // a record may lag the cash: look again before stopping
        say("cash check: looking again in 2 minutes");
    }
}

asio::awaitable<void> Account::keep_checking() {
    while (!stopping_) {
        timer_.expires_after(every_);
        try {
            co_await timer_.async_wait(asio::use_awaitable);
        } catch (const std::exception&) {
        }
        if (!stopping_ && !checking_ && state_.subscribed()) co_await check(false);
    }
    --tasks_;
}
