#include "sync.hpp"
#include "schedule.hpp"
#include <map>

namespace http = beast::http;
using namespace std::chrono_literals;

bool http_ok(const HttpReply& r) { return r.status >= 200 && r.status < 300; }

asio::awaitable<void> sleep_for(std::chrono::milliseconds d) {
    asio::steady_timer t(co_await asio::this_coro::executor, d);
    co_await t.async_wait(asio::use_awaitable);
}

asio::awaitable<std::optional<OrderUpdate>> find_by_client_id(Rest& rest, const std::string& ticker, const std::string& cid) {
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/orders?limit=200&ticker=" + ticker + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!http_ok(r)) throw std::runtime_error("could not look the order up");
        for (auto& u : parse_orders_list(r.body, &cursor))
            if (u.client_order_id == cid) co_return u;
        if (cursor.empty()) break;
    }
    co_return std::nullopt;
}

asio::awaitable<bool> refresh(Rest& rest, Ledger& ledger, const std::string& cid) {
    const Order* o = ledger.orders().find(cid);
    if (!o || terminal(o->state)) co_return true;
    std::optional<OrderUpdate> u;
    if (!o->order_id.empty()) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/orders/" + o->order_id);
        if (!http_ok(r)) throw std::runtime_error("could not look order " + cid + " up");
        u = parse_order(r.body);
    } else {
        u = co_await find_by_client_id(rest, o->intent.ticker, cid);
        o = ledger.orders().find(cid);
        if (!u && o && wall_ns() - o->updated_ns > 60'000'000'000) {
            ledger.missing(cid, wall_ns());
            co_return true;
        }
    }
    if (!u) co_return true;
    co_return ledger.status(u->order_id, cid, u->status, u->fill_e2, u->remaining_e2, u->kalshi_ms, wall_ns());
}

asio::awaitable<int> sync_fills(Rest& rest, Ledger& ledger) {
    int added = 0;
    std::string cursor;
    for (int page = 0; page < 10; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/fills?limit=200" + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!http_ok(r)) throw std::runtime_error("could not read fills");
        for (auto& f : parse_fills_list(r.body, &cursor)) {
            const Order* o = ledger.orders().by_order_id(f.order_id);
            if (!o || o->trade_ids.count(f.trade_id)) continue;
            ledger.fill(f.trade_id, f.order_id, o->intent.client_id, f.count_e2, f.fee_e4, wall_ns());
            ++added;
        }
        if (cursor.empty()) break;
    }
    co_return added;
}

asio::awaitable<std::vector<std::string>> sync_orders(Rest& rest, Ledger& ledger) {
    std::vector<std::string> open, misfits;
    for (auto& [cid, o] : ledger.orders().all())
        if (!terminal(o.state)) open.push_back(cid);
    for (auto& cid : open)
        if (!co_await refresh(rest, ledger, cid)) misfits.push_back(cid);
    co_await sync_fills(rest, ledger);
    // Forget events that settled more than 10 minutes ago, once nothing on them can still change.
    std::map<std::string, bool> settled;
    const int64_t now = wall_ns() / 1'000'000'000;
    for (auto& [cid, o] : ledger.orders().all()) {
        const int64_t close = event_close_s(o.intent.event);
        const bool done = close && now > close + 600 && terminal(o.state);
        auto it = settled.find(o.intent.event);
        settled[o.intent.event] = (it == settled.end() ? true : it->second) && done;
    }
    for (auto& [event, done] : settled)
        if (done) ledger.settled(event, wall_ns());
    co_return misfits;
}

asio::awaitable<std::vector<OrderUpdate>> resting_at_kalshi(Rest& rest) {
    std::vector<OrderUpdate> out;
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/orders?status=resting&limit=200" + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!http_ok(r)) throw std::runtime_error("could not list resting orders");
        for (auto& u : parse_orders_list(r.body, &cursor)) out.push_back(u);
        if (cursor.empty()) break;
    }
    co_return out;
}

asio::awaitable<std::vector<PositionUpdate>> positions_at_kalshi(Rest& rest) {
    std::vector<PositionUpdate> out;
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/positions?count_filter=position&settlement_status=unsettled&limit=1000" +
                                                         (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!http_ok(r)) throw std::runtime_error("could not read positions");
        for (auto& p : parse_positions(r.body, &cursor)) out.push_back(p);
        if (cursor.empty()) break;
    }
    co_return out;
}

asio::awaitable<std::optional<int64_t>> shard_cash(Rest& rest, int64_t shard) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/balance");
    if (!http_ok(r)) co_return std::nullopt;
    co_return parse_shard_balance(r.body, shard);
}

asio::awaitable<HttpReply> cancel_order(Rest& rest, const std::string& order_id, const std::string& ticker) {
    co_return co_await rest.call(http::verb::delete_, "/portfolio/events/orders/" + order_id + "?market_ticker=" + ticker);
}

asio::awaitable<HttpReply> amend_expiry(Rest& rest, const Order& o, int64_t expire_s) {
    co_return co_await rest.call(http::verb::post, "/portfolio/events/orders/" + o.order_id + "/amend", amend_expiry_body(o, expire_s));
}

asio::awaitable<std::optional<bool>> trading_active(Rest& rest) {
    HttpReply r;
    try {
        r = co_await rest.call(http::verb::get, "/exchange/status");
    } catch (const std::exception&) {
        co_return std::nullopt;
    }
    if (!http_ok(r)) co_return std::nullopt;
    co_return parse_trading_active(r.body);
}

asio::awaitable<HttpReply> create_group(Rest& rest, int64_t contracts, int64_t shard) {
    co_return co_await rest.call(http::verb::post, "/portfolio/order_groups/create", order_group_body(contracts, shard));
}

asio::awaitable<std::vector<OrderGroup>> list_groups(Rest& rest) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/order_groups");
    if (!http_ok(r)) throw std::runtime_error("order groups: HTTP " + std::to_string(r.status));
    co_return parse_order_groups(r.body);
}

asio::awaitable<std::optional<OrderGroup>> get_group(Rest& rest, const std::string& id) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/order_groups/" + id);
    if (!http_ok(r)) co_return std::nullopt;
    co_return parse_order_group(r.body, id);
}

static std::string on_shard(int64_t shard) { return "?exchange_index=" + std::to_string(shard); }

asio::awaitable<HttpReply> trigger_group(Rest& rest, const std::string& id, int64_t shard) {
    co_return co_await rest.call(http::verb::put, "/portfolio/order_groups/" + id + "/trigger" + on_shard(shard), "{}");
}

asio::awaitable<HttpReply> reset_group(Rest& rest, const std::string& id, int64_t shard) {
    co_return co_await rest.call(http::verb::put, "/portfolio/order_groups/" + id + "/reset" + on_shard(shard), "{}");
}

asio::awaitable<HttpReply> delete_group(Rest& rest, const std::string& id, int64_t shard) {
    co_return co_await rest.call(http::verb::delete_, "/portfolio/order_groups/" + id + on_shard(shard));
}

asio::awaitable<int> delete_all_groups(Rest& rest) {
    int n = 0;
    for (auto& g : co_await list_groups(rest))
        if (http_ok(co_await delete_group(rest, g.id, g.exchange_index))) ++n;
    co_return n;
}

asio::awaitable<CancelAll> cancel_all(Rest& rest, Ledger& ledger) {
    CancelAll out;
    for (auto& [cid, o] : ledger.orders().all())
        if (o.state == State::Resting || o.state == State::Partial) ledger.cancel_sent(cid, wall_ns());
    auto r = co_await rest.call(http::verb::delete_, "/portfolio/events/orders");
    out.http_status = r.status;
    out.took_ms = (r.recv_ns - r.sent_ns) / 1'000'000;
    // Groups next, so nothing new can rest in them while the rest is checked.
    try {
        for (auto& g : co_await list_groups(rest)) {
            if (g.triggered) continue;
            auto t = co_await trigger_group(rest, g.id, g.exchange_index);
            if (http_ok(t)) ++out.groups_triggered;
            else out.group_error = "order group " + g.id + " not triggered: HTTP " + std::to_string(t.status);
        }
    } catch (const std::exception& e) {
        out.group_error = e.what();
    }
    // Never trust the cancel-all alone: check, and cancel whatever is left one by one.
    for (out.rounds = 1; out.rounds <= 3; ++out.rounds) {
        auto left = co_await resting_at_kalshi(rest);
        out.left = left.size();
        if (left.empty()) break;
        for (auto& u : left) co_await cancel_order(rest, u.order_id, u.ticker);
        co_await sleep_for(1s);
    }
    if (out.rounds > 3) out.rounds = 3;
    co_return out;
}
