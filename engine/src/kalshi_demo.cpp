// Talks to Kalshi's demo exchange by hand, to try the engine's parts one at a time. Play money only: the demo address
// is the only one the engine knows. The key is read from ~/.kalshi-demo (key_id, private_key.pem).
//
// Every order goes through the risk gate and is written to the journal before it is sent. A request that gets no reply
// is looked up, never resent (TRADING-MECHANISM Section 6).
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "money.hpp"
#include "rest.hpp"
#include "risk.hpp"
#include "schedule.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <openssl/rand.h>

namespace http = beast::http;
using namespace std::chrono_literals;

static const char* usage =
    "usage: kalshi_demo [--key-dir DIR] [--journal FILE] COMMAND\n"
    "  balance                         cash on the demo account, in total and on each shard\n"
    "  fund-shard DOLLARS              move cash from shard 0 to shard 2, where KXBTCD trades\n"
    "  markets                         the next hourly KXBTCD event: strikes with best prices and sizes\n"
    "  rest TICKER yes|no CENTS [MIN]  rest 1 contract (post-only, expires after MIN minutes, default 10)\n"
    "  take TICKER yes|no CENTS        take 1 contract at CENTS or better (immediate-or-cancel)\n"
    "  cancel ID                       cancel one order (our client ID or Kalshi's order ID)\n"
    "  cancel-all                      the kill switch: cancel every resting order, then check none is left\n"
    "  sync                            bring the journal up to date with Kalshi, then show our orders\n"
    "  status                          our orders as the journal has them (no request sent)\n"
    "  orders                          resting orders as Kalshi has them\n"
    "  get PATH                        any read-only request, printed as received (e.g. get /portfolio/positions)\n";

static constexpr int64_t kxbtcd_shard = 2;

struct App {
    Rest& rest;
    Ledger& ledger;
    RiskGate gate;
};

static std::string dollars(int64_t cents) {
    char b[32];
    std::snprintf(b, sizeof b, "%s$%lld.%02lld", cents < 0 ? "-" : "", (long long)(std::llabs(cents) / 100), (long long)(std::llabs(cents) % 100));
    return b;
}

static std::string random_hex(int bytes) {
    unsigned char r[16];
    if (bytes > 16 || RAND_bytes(r, bytes) != 1) throw std::runtime_error("no random bytes");
    std::string s;
    char b[3];
    for (int i = 0; i < bytes; ++i) { std::snprintf(b, sizeof b, "%02x", r[i]); s += b; }
    return s;
}

static std::string uuid4() {
    std::string h = random_hex(16);
    h[12] = '4';
    h[16] = "89ab"[std::strtol(h.substr(16, 1).c_str(), nullptr, 16) & 3];
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
}

static asio::awaitable<void> sleep_for(std::chrono::milliseconds d) {
    asio::steady_timer t(co_await asio::this_coro::executor, d);
    co_await t.async_wait(asio::use_awaitable);
}

static bool ok(const HttpReply& r) {
    if (r.status >= 200 && r.status < 300) return true;
    std::fprintf(stderr, "request failed: %s\n", r.status ? ("HTTP " + std::to_string(r.status) + ": " + r.body).c_str() : r.error.c_str());
    return false;
}

static std::string ms_taken(const HttpReply& r) { return std::to_string((r.recv_ns - r.sent_ns) / 1'000'000) + " ms"; }

static std::string describe(const Order& o) {
    char b[256];
    std::snprintf(b, sizeof b, "%-28s %-3s %2lld¢ %-4s %-13s filled %lld, fees %s%s%s", o.intent.ticker.c_str(),
                  o.intent.side == Buy::Yes ? "YES" : "NO", (long long)(o.intent.price_e4 / 100), o.intent.rest ? "rest" : "take",
                  state_name(o.state), (long long)(o.filled_e2 / 100), money::price_str(o.fees_e4).c_str(), o.note.empty() ? "" : ", ",
                  o.note.c_str());
    return b;
}

static asio::awaitable<std::optional<int64_t>> shard_cash(Rest& rest, int64_t shard) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/balance");
    if (!ok(r)) co_return std::nullopt;
    co_return parse_shard_balance(r.body, shard);
}

static asio::awaitable<std::optional<Quote>> market(Rest& rest, const std::string& ticker) {
    auto r = co_await rest.call(http::verb::get, "/markets?tickers=" + ticker);
    if (!ok(r)) co_return std::nullopt;
    for (auto& q : parse_markets(r.body, nullptr))
        if (q.ticker == ticker) co_return q;
    co_return std::nullopt;
}

// Looks for an order Kalshi may or may not have by its client ID, among the orders on its market.
static asio::awaitable<std::optional<OrderUpdate>> find_by_client_id(Rest& rest, const std::string& ticker, const std::string& cid) {
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/orders?limit=200&ticker=" + ticker + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!ok(r)) throw std::runtime_error("could not look the order up");
        for (auto& u : parse_orders_list(r.body, &cursor))
            if (u.client_order_id == cid) co_return u;
        if (cursor.empty()) break;
    }
    co_return std::nullopt;
}

// Brings one order up to date. An unknown order that Kalshi still doesn't have a minute later never reached it.
static asio::awaitable<void> refresh(App& a, const std::string& cid) {
    const Order* o = a.ledger.orders().find(cid);
    if (!o || terminal(o->state)) co_return;
    std::optional<OrderUpdate> u;
    if (!o->order_id.empty()) {
        auto r = co_await a.rest.call(http::verb::get, "/portfolio/orders/" + o->order_id);
        if (ok(r)) u = parse_order(r.body);
    } else {
        u = co_await find_by_client_id(a.rest, o->intent.ticker, cid);
        o = a.ledger.orders().find(cid);
        if (!u && o && wall_ns() - o->updated_ns > 60'000'000'000) {
            a.ledger.missing(cid, wall_ns());
            co_return;
        }
    }
    if (u && !a.ledger.status(u->order_id, cid, u->status, u->fill_e2, u->remaining_e2, u->kalshi_ms, wall_ns()))
        std::printf("note: Kalshi's report on %s did not fit our record; Kalshi's was kept\n", cid.c_str());
}

// Records fills on our orders that the journal doesn't have yet.
static asio::awaitable<int> sync_fills(App& a) {
    int added = 0;
    std::string cursor;
    for (int page = 0; page < 10; ++page) {
        auto r = co_await a.rest.call(http::verb::get, "/portfolio/fills?limit=200" + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!ok(r)) break;
        for (auto& f : parse_fills_list(r.body, &cursor)) {
            const Order* o = a.ledger.orders().by_order_id(f.order_id);
            if (!o || o->trade_ids.count(f.trade_id)) continue;
            a.ledger.fill(f.trade_id, f.order_id, o->intent.client_id, f.count_e2, f.fee_e4, wall_ns());
            ++added;
        }
        if (cursor.empty()) break;
    }
    co_return added;
}

static asio::awaitable<void> sync_all(App& a) {
    std::vector<std::string> open;
    for (auto& [cid, o] : a.ledger.orders().all())
        if (!terminal(o.state)) open.push_back(cid);
    for (auto& cid : open) co_await refresh(a, cid);
    co_await sync_fills(a);
    // Forget events that settled more than 10 minutes ago, once nothing on them can still change.
    std::map<std::string, bool> settled;
    int64_t now = wall_ns() / 1'000'000'000;
    for (auto& [cid, o] : a.ledger.orders().all()) {
        int64_t close = event_close_s(o.intent.event);
        bool done = close && now > close + 600 && terminal(o.state);
        auto it = settled.find(o.intent.event);
        settled[o.intent.event] = (it == settled.end() ? true : it->second) && done;
    }
    for (auto& [event, done] : settled)
        if (done) a.ledger.settled(event, wall_ns());
}

static void print_status(App& a) {
    auto& all = a.ledger.orders().all();
    if (all.empty()) std::printf("No orders on unsettled events in the journal.\n");
    for (auto& [cid, o] : all) std::printf("  %s  %s\n", cid.c_str(), describe(o).c_str());
    std::printf("At risk in total: %s of %s allowed.\n", dollars(a.ledger.orders().total_risk_cents()).c_str(),
                dollars(a.gate.limits().open_risk_cents).c_str());
}

static asio::awaitable<int> place(App& a, std::vector<std::string> args, bool rest) {
    if (args.size() < 3 || args.size() > 4 || (args[1] != "yes" && args[1] != "no")) { std::fputs(usage, stderr); co_return 2; }
    char* end = nullptr;
    long cents = std::strtol(args[2].c_str(), &end, 10);
    long minutes = args.size() == 4 ? std::strtol(args[3].c_str(), nullptr, 10) : 10;
    if (*end || cents < 1 || cents > 99 || (args.size() == 4 && (!rest || minutes < 1))) { std::fputs(usage, stderr); co_return 2; }

    co_await sync_all(a);
    auto q = co_await market(a.rest, args[0]);
    if (!q) { std::fprintf(stderr, "no such market: %s\n", args[0].c_str()); co_return 1; }
    int64_t now = wall_ns() / 1'000'000'000, close = q->close_ms / 1000;
    if (q->status != "active") { std::fprintf(stderr, "refused: the market is %s, not open for trading\n", q->status.c_str()); co_return 1; }
    if (now >= close - 75) { std::fprintf(stderr, "refused: within 75 seconds of settlement\n"); co_return 1; }
    auto cash = co_await shard_cash(a.rest, q->exchange_index);
    if (!cash) { std::fprintf(stderr, "could not read the cash on shard %lld\n", (long long)q->exchange_index); co_return 1; }

    Intent i;
    i.client_id = "demo-" + std::to_string(wall_ns() / 1'000'000) + "-" + random_hex(3);
    i.ticker = q->ticker;
    i.event = q->event;
    i.side = args[1] == "yes" ? Buy::Yes : Buy::No;
    i.price_e4 = cents * 100;
    i.count_e2 = 100;
    i.rest = rest;
    i.expire_s = rest ? std::min(now + minutes * 60, close - 75) : 0;
    i.reason = "by hand from kalshi_demo";
    // Size shown at our price or better: YES is bought from offers, NO from YES bids.
    int64_t shown = i.side == Buy::Yes ? (q->ask_e2 && q->yes_ask_e4 <= yes_price_e4(i) ? q->ask_e2 : 0)
                                       : (q->bid_e2 && q->yes_bid_e4 >= yes_price_e4(i) ? q->bid_e2 : 0);
    Verdict v = a.gate.check(i, a.ledger.orders(), shown, *cash);
    if (!v.ok) { std::fprintf(stderr, "risk check refused: %s\n", v.why.c_str()); co_return 1; }

    a.ledger.add(i, wall_ns());
    a.ledger.sent(i.client_id, wall_ns());
    auto r = co_await a.rest.call(http::verb::post, "/portfolio/events/orders", create_order_body(i));
    Reply rep = classify(r.status, r.body);
    switch (rep.kind) {
    case Reply::Accepted: {
        auto c = parse_created(r.body);
        if (c) a.ledger.created(i.client_id, c->order_id, c->fill_e2, c->remaining_e2, wall_ns());
        else a.ledger.unknown(i.client_id, wall_ns());
        std::printf("Kalshi accepted it in %s.\n", ms_taken(r).c_str());
        break;
    }
    case Reply::Unknown:
        a.ledger.unknown(i.client_id, wall_ns());
        std::printf("No clear answer (%s); looking the order up instead of resending.\n",
                    r.status ? ("HTTP " + std::to_string(r.status) + " " + rep.code).c_str() : r.error.c_str());
        for (int k = 0; k < 3 && a.ledger.orders().find(i.client_id)->state == State::Unknown; ++k) {
            co_await sleep_for(1s);
            co_await refresh(a, i.client_id);
        }
        break;
    default:
        a.ledger.rejected(i.client_id, (rep.code.empty() ? "HTTP " + std::to_string(r.status) : rep.code) + (rep.detail.empty() ? "" : ": " + rep.detail), wall_ns());
        std::printf("Kalshi rejected it (HTTP %d): %s\n", r.status, r.body.c_str());
    }
    if (a.ledger.orders().find(i.client_id)->filled_e2 > 0) {
        co_await sleep_for(500ms);
        co_await sync_fills(a);
    }
    std::printf("  %s  %s\n", i.client_id.c_str(), describe(*a.ledger.orders().find(i.client_id)).c_str());
    co_return a.ledger.orders().find(i.client_id)->state == State::Rejected ? 1 : 0;
}

static const Order* find_any(App& a, const std::string& id) {
    if (auto o = a.ledger.orders().find(id)) return o;
    return a.ledger.orders().by_order_id(id);
}

static asio::awaitable<int> cancel(App& a, std::string id) {
    co_await sync_all(a);
    const Order* o = find_any(a, id);
    if (!o) { std::fprintf(stderr, "not in the journal: %s\n", id.c_str()); co_return 1; }
    std::string cid = o->intent.client_id, oid = o->order_id;
    if (terminal(o->state) || oid.empty()) {
        std::printf("Nothing to cancel: %s\n", describe(*o).c_str());
        co_return 0;
    }
    a.ledger.cancel_sent(cid, wall_ns());
    auto r = co_await a.rest.call(http::verb::delete_, "/portfolio/events/orders/" + oid);
    std::printf("Cancel request: HTTP %d in %s%s%s\n", r.status, ms_taken(r).c_str(), r.status >= 300 ? ": " : "", r.status >= 300 ? r.body.c_str() : "");
    co_await refresh(a, cid);
    co_await sync_fills(a);
    std::printf("  %s  %s\n", cid.c_str(), describe(*a.ledger.orders().find(cid)).c_str());
    co_return terminal(a.ledger.orders().find(cid)->state) ? 0 : 1;
}

static asio::awaitable<std::vector<OrderUpdate>> resting_at_kalshi(Rest& rest) {
    std::vector<OrderUpdate> out;
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        auto r = co_await rest.call(http::verb::get, "/portfolio/orders?status=resting&limit=200" + (cursor.empty() ? "" : "&cursor=" + cursor));
        if (!ok(r)) throw std::runtime_error("could not list resting orders");
        for (auto& u : parse_orders_list(r.body, &cursor)) out.push_back(u);
        if (cursor.empty()) break;
    }
    co_return out;
}

static asio::awaitable<int> cancel_all(App& a) {
    for (auto& [cid, o] : a.ledger.orders().all())
        if (o.state == State::Resting || o.state == State::Partial) a.ledger.cancel_sent(cid, wall_ns());
    auto r = co_await a.rest.call(http::verb::delete_, "/portfolio/events/orders");
    std::printf("Cancel-all request: HTTP %d in %s%s%s\n", r.status, ms_taken(r).c_str(), r.status >= 300 ? ": " : "", r.status >= 300 ? r.body.c_str() : "");
    // Never trust the cancel-all alone: check, and cancel whatever is left one by one.
    for (int round = 0; round < 3; ++round) {
        auto left = co_await resting_at_kalshi(a.rest);
        if (left.empty()) {
            co_await sync_all(a);
            std::printf("No resting orders left.\n");
            print_status(a);
            co_return 0;
        }
        std::printf("%zu still resting; canceling one by one.\n", left.size());
        for (auto& u : left) co_await a.rest.call(http::verb::delete_, "/portfolio/events/orders/" + u.order_id);
        co_await sleep_for(1s);
    }
    std::fprintf(stderr, "ORDERS ARE STILL RESTING after the kill switch; check the demo website.\n");
    co_return 1;
}

static asio::awaitable<int> balance(Rest& rest) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/balance");
    if (!ok(r)) co_return 1;
    auto c = parse_balance(r.body);
    if (!c) { std::fprintf(stderr, "unexpected reply: %s\n", r.body.c_str()); co_return 1; }
    std::printf("Cash on the %s account: %s.", rest.venue().name.c_str(), dollars(*c).c_str());
    for (int64_t s = 0; s < 5; ++s)
        if (auto b = parse_shard_balance(r.body, s); b && *b) std::printf(" Shard %lld: %s%s.", (long long)s, dollars(*b).c_str(), s == kxbtcd_shard ? " (KXBTCD)" : "");
    std::printf("\n");
    co_return 0;
}

static asio::awaitable<int> fund_shard(Rest& rest, std::string amount) {
    auto c = money::parse(amount, 2);
    if (!c || *c <= 0) { std::fputs(usage, stderr); co_return 2; }
    auto before = co_await shard_cash(rest, kxbtcd_shard);
    auto r = co_await rest.call(http::verb::post, "/portfolio/intra_exchange_instance_transfer", transfer_body(0, kxbtcd_shard, *c, uuid4()));
    if (!ok(r)) co_return 1;
    std::printf("Transfer of %s to shard %lld accepted; Kalshi applies it shortly.\n", dollars(*c).c_str(), (long long)kxbtcd_shard);
    for (int k = 0; k < 10; ++k) {
        co_await sleep_for(1s);
        auto now = co_await shard_cash(rest, kxbtcd_shard);
        if (now && before && *now != *before) {
            std::printf("Shard %lld now holds %s.\n", (long long)kxbtcd_shard, dollars(*now).c_str());
            co_return 0;
        }
    }
    std::printf("Not visible after 10 seconds; run `balance` again in a minute.\n");
    co_return 0;
}

static asio::awaitable<int> markets(Rest& rest) {
    int64_t now = wall_ns() / 1'000'000'000;
    auto r = co_await rest.call(http::verb::get, "/markets?series_ticker=KXBTCD&status=open&limit=1000&min_close_ts=" +
                                                     std::to_string(now + 75) + "&max_close_ts=" + std::to_string(now + 3 * 3600));
    if (!ok(r)) co_return 1;
    auto qs = parse_markets(r.body, nullptr);
    if (qs.empty()) { std::printf("No open hourly KXBTCD markets in the next 3 hours.\n"); co_return 0; }
    int64_t first = std::min_element(qs.begin(), qs.end(), [](auto& x, auto& y) { return x.close_ms < y.close_ms; })->close_ms;
    std::erase_if(qs, [&](auto& q) { return q.close_ms != first; });
    std::sort(qs.begin(), qs.end(), [](auto& x, auto& y) { return x.strike < y.strike; });
    int shown = 0;
    std::printf("%s settles in %lld minutes (shard %lld). Strikes with any bid or offer:\n", qs[0].event.c_str(),
                (long long)((first / 1000 - now) / 60), (long long)qs[0].exchange_index);
    std::printf("  %-32s %10s %10s\n", "ticker", "YES bid", "YES ask");
    for (auto& q : qs) {
        if (!q.bid_e2 && !q.ask_e2) continue;
        auto side = [](int64_t p, int64_t n) { return n ? std::to_string(p / 100) + "c x" + std::to_string(n / 100) : std::string("-"); };
        std::printf("  %-32s %10s %10s\n", q.ticker.c_str(), side(q.yes_bid_e4, q.bid_e2).c_str(), side(q.yes_ask_e4, q.ask_e2).c_str());
        ++shown;
    }
    std::printf("%d of %zu strikes have a bid or offer.\n", shown, qs.size());
    co_return 0;
}

static asio::awaitable<int> orders(App& a) {
    auto left = co_await resting_at_kalshi(a.rest);
    if (left.empty()) std::printf("No resting orders at Kalshi.\n");
    for (auto& u : left)
        std::printf("  %-28s %-8s remaining %lld  %s  %s\n", u.ticker.c_str(), u.status.c_str(), (long long)(u.remaining_e2 / 100),
                    u.client_order_id.c_str(), a.ledger.orders().by_order_id(u.order_id) || a.ledger.orders().find(u.client_order_id) ? "" : "(not in our journal)");
    co_return 0;
}

static asio::awaitable<int> get(Rest& rest, std::string path) {
    auto r = co_await rest.call(http::verb::get, path);
    std::printf("HTTP %d %s\n%s\n", r.status, r.error.c_str(), r.body.c_str());
    co_return r.status >= 200 && r.status < 300 ? 0 : 1;
}

static asio::awaitable<int> run(App& a, std::vector<std::string> v) {
    std::string c = v[0];
    std::vector<std::string> args(v.begin() + 1, v.end());
    if (c == "balance" && args.empty()) co_return co_await balance(a.rest);
    if (c == "fund-shard" && args.size() == 1) co_return co_await fund_shard(a.rest, args[0]);
    if (c == "markets" && args.empty()) co_return co_await markets(a.rest);
    if (c == "rest" || c == "take") co_return co_await place(a, args, c == "rest");
    if (c == "cancel" && args.size() == 1) co_return co_await cancel(a, args[0]);
    if (c == "cancel-all" && args.empty()) co_return co_await cancel_all(a);
    if (c == "sync" && args.empty()) { co_await sync_all(a); print_status(a); co_return 0; }
    if (c == "status" && args.empty()) { print_status(a); co_return 0; }
    if (c == "orders" && args.empty()) co_return co_await orders(a);
    if (c == "get" && args.size() == 1 && args[0].starts_with("/")) co_return co_await get(a.rest, args[0]);
    std::fputs(usage, stderr);
    co_return 2;
}

int main(int argc, char** argv) {
    std::vector<std::string> v(argv + 1, argv + argc);
    const char* home = std::getenv("HOME");
    std::string key_dir = std::string(home ? home : ".") + "/.kalshi-demo", journal = ENGINE_DATA_DIR "/demo_journal.jsonl";
    while (v.size() >= 2 && (v[0] == "--key-dir" || v[0] == "--journal")) {
        (v[0] == "--key-dir" ? key_dir : journal) = v[1];
        v.erase(v.begin(), v.begin() + 2);
    }
    if (v.empty()) { std::fputs(usage, stderr); return 2; }
    try {
        Signer signer(key_dir + "/key_id", key_dir + "/private_key.pem");
        std::filesystem::create_directories(std::filesystem::path(journal).parent_path());
        Ledger ledger(journal);
        if (ledger.skipped()) std::printf("note: %zu unreadable journal lines skipped (cut short by a crash)\n", ledger.skipped());
        asio::io_context io(1);
        asio::ssl::context tls(asio::ssl::context::tls_client);
        tls.set_default_verify_paths();
        Rest rest(tls, demo_venue(), &signer);
        App a{rest, ledger, RiskGate{}};
        int code = 1;
        asio::co_spawn(io, run(a, v), [&](std::exception_ptr e, int c) {
            code = c;
            if (e) try { std::rethrow_exception(e); } catch (const std::exception& x) { std::fprintf(stderr, "error: %s\n", x.what()); code = 1; }
        });
        io.run();
        return code;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
