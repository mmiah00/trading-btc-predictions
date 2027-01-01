// Talks to Kalshi's demo exchange by hand, to try the engine's parts one at a time. Play money only: the demo address
// is the only one the engine knows. The key is read from ~/.kalshi-demo (key_id, private_key.pem).
//
// Every order goes through the risk gate and is written to the journal before it is sent. A request that gets no reply
// is looked up, never resent (TRADING-MECHANISM Section 6).
#include "account.hpp"
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "market_feed.hpp"
#include "money.hpp"
#include "rest.hpp"
#include "risk.hpp"
#include "sync.hpp"
#include "reconcile.hpp"
#include "schedule.hpp"
#include "stops.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <openssl/rand.h>
#include <simdjson.h>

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
    "  get PATH                        any read-only request, printed as received (e.g. get /portfolio/positions)\n"
    "  feed-test                       the private WebSocket feeds and the restart check, tested end to end with play\n"
    "                                  money: two 1c bids rested and canceled, one contract bought at 30c or less\n"
    "  group-test                      order groups and the kill switch, tested end to end with play money: 1c bids\n"
    "                                  that don't fill, and two contracts bought at 30c or less to trip a group\n"
    "  demo-tests                      post-only rejection, expiry, an unanswered order, a duplicate, a dropped\n"
    "                                  connection, cancels racing fills (1c each) and the rate limit, end to end\n"
    "  pause-test                      cancel-on-pause at the demo's daily pause (07:45-08:00 New York time); start it\n"
    "                                  within 3 hours before, and keep the computer awake for about 20 minutes after\n"
    "  book-test                       the engine's own book feed: markets added, the relayed index, books against\n"
    "                                  REST, our 1c bid seen on it, a lost message and a dropped connection repaired\n"
    "  amend-test                      E9-M's expiry renewal: a 1c bid that won't fill, its expiry pushed out by an\n"
    "                                  amend (same order, still resting past its first expiry), then canceled\n"
    "  result-test                     the loss stops' inputs against Kalshi's settlement records (no orders): each\n"
    "                                  settled market's result as GET /markets gives it, and what the stops make of it\n"
    "  cash-test                       the cash check on the whole history of shard 2 (no orders): from $0, Kalshi's\n"
    "                                  transfers, fills and settlements must explain the cash there now\n";

static constexpr int64_t kxbtcd_shard = 2;

struct App {
    Rest& rest;
    Ledger& ledger;
    RiskGate gate;
    asio::io_context& io;
    asio::ssl::context& tls;
    const Signer* signer;
    std::string journal;
};

// The demo tool's limits are shares of the demo account's cash when it is first read (plan Decision 95).
static Verdict demo_check(App& a, const Intent& i, const Orders& orders, int64_t shown_e2, int64_t cash_cents) {
    if (a.gate.basis_cents() <= 0) a.gate.set_basis(cash_cents);
    return a.gate.check(i, orders, shown_e2, cash_cents);
}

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



static std::string ms_taken(const HttpReply& r) { return std::to_string((r.recv_ns - r.sent_ns) / 1'000'000) + " ms"; }

static std::string describe(const Order& o) {
    char b[256];
    std::snprintf(b, sizeof b, "%-28s %-3s %2lld¢ %-4s %-13s filled %lld, fees %s%s%s", o.intent.ticker.c_str(),
                  o.intent.side == Buy::Yes ? "YES" : "NO", (long long)(o.intent.price_e4 / 100), o.intent.rest ? "rest" : "take",
                  state_name(o.state), (long long)(o.filled_e2 / 100), money::price_str(o.fees_e4).c_str(), o.note.empty() ? "" : ", ",
                  o.note.c_str());
    return b;
}


static asio::awaitable<std::optional<Quote>> market(Rest& rest, const std::string& ticker) {
    auto r = co_await rest.call(http::verb::get, "/markets?tickers=" + ticker);
    if (!http_ok(r)) co_return std::nullopt;
    for (auto& q : parse_markets(r.body, nullptr))
        if (q.ticker == ticker) co_return q;
    co_return std::nullopt;
}





// Brings one order up to date (sync.hpp), saying so when Kalshi's report didn't fit our record.
static asio::awaitable<void> refresh(App& a, const std::string& cid) {
    if (!co_await refresh(a.rest, a.ledger, cid)) std::printf("note: Kalshi's report on %s did not fit our record; Kalshi's was kept\n", cid.c_str());
}

static asio::awaitable<void> sync_all(App& a) {
    for (auto& cid : co_await sync_orders(a.rest, a.ledger))
        std::printf("note: Kalshi's report on %s did not fit our record; Kalshi's was kept\n", cid.c_str());
}

static void print_status(App& a) {
    auto& all = a.ledger.orders().all();
    if (all.empty()) std::printf("No orders on unsettled events in the journal.\n");
    for (auto& [cid, o] : all) std::printf("  %s  %s\n", cid.c_str(), describe(o).c_str());
    std::printf("At risk in total: %s of %s allowed.\n", dollars(a.ledger.orders().total_risk_cents()).c_str(),
                dollars(a.gate.open_risk_cents()).c_str());
}

// One contract on market q. A resting order expires after `minutes`, and at the latest 75 seconds before the close.
static Intent intent_for(const Quote& q, Buy side, int64_t cents, bool rest, int64_t minutes, const std::string& reason) {
    const int64_t now = wall_ns() / 1'000'000'000, close = q.close_ms / 1000;
    Intent i;
    i.client_id = "demo-" + std::to_string(wall_ns() / 1'000'000) + "-" + random_hex(3);
    i.ticker = q.ticker;
    i.event = q.event;
    i.side = side;
    i.price_e4 = cents * 100;
    i.count_e2 = 100;
    i.rest = rest;
    i.expire_s = rest ? std::min(now + minutes * 60, close - 75) : 0;
    i.reason = reason;
    return i;
}

// Size shown at the order's price or better: YES is bought from offers, NO from YES bids.
static int64_t shown_for(const Quote& q, const Intent& i) {
    return i.side == Buy::Yes ? (q.ask_e2 && q.yes_ask_e4 <= yes_price_e4(i) ? q.ask_e2 : 0)
                              : (q.bid_e2 && q.yes_bid_e4 >= yes_price_e4(i) ? q.bid_e2 : 0);
}

static asio::awaitable<HttpReply> send_order(App& a, const Intent& i, const std::string& group = "");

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

    Intent i = intent_for(*q, args[1] == "yes" ? Buy::Yes : Buy::No, cents, rest, minutes, "by hand from kalshi_demo");
    Verdict v = demo_check(a, i, a.ledger.orders(), shown_for(*q, i), *cash);
    if (!v.ok) { std::fprintf(stderr, "risk check refused: %s\n", v.why.c_str()); co_return 1; }
    co_await send_order(a, i);
    if (a.ledger.orders().find(i.client_id)->filled_e2 > 0) {
        co_await sleep_for(500ms);
        co_await sync_fills(a.rest, a.ledger);
    }
    std::printf("  %s  %s\n", i.client_id.c_str(), describe(*a.ledger.orders().find(i.client_id)).c_str());
    co_return a.ledger.orders().find(i.client_id)->state == State::Rejected ? 1 : 0;
}

// Journals the order, sends it (in an order group if given) and records Kalshi's answer. An unclear answer is looked
// up, never resent.
static asio::awaitable<HttpReply> send_order(App& a, const Intent& i, const std::string& group) {
    a.ledger.add(i, wall_ns());
    a.ledger.sent(i.client_id, wall_ns());
    auto r = co_await a.rest.call(http::verb::post, "/portfolio/events/orders", create_order_body(i, group));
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
    co_return r;
}

static const Order* find_any(App& a, const std::string& id) {
    if (auto o = a.ledger.orders().find(id)) return o;
    return a.ledger.orders().by_order_id(id);
}

static asio::awaitable<int> cancel(App& a, std::string id) {
    co_await sync_all(a);
    const Order* o = find_any(a, id);
    if (!o) { std::fprintf(stderr, "not in the journal: %s\n", id.c_str()); co_return 1; }
    std::string cid = o->intent.client_id, oid = o->order_id, ticker = o->intent.ticker;
    if (terminal(o->state) || oid.empty()) {
        std::printf("Nothing to cancel: %s\n", describe(*o).c_str());
        co_return 0;
    }
    a.ledger.cancel_sent(cid, wall_ns());
    auto r = co_await cancel_order(a.rest, oid, ticker);
    std::printf("Cancel request: HTTP %d in %s%s%s\n", r.status, ms_taken(r).c_str(), r.status >= 300 ? ": " : "", r.status >= 300 ? r.body.c_str() : "");
    co_await refresh(a, cid);
    co_await sync_fills(a.rest, a.ledger);
    std::printf("  %s  %s\n", cid.c_str(), describe(*a.ledger.orders().find(cid)).c_str());
    co_return terminal(a.ledger.orders().find(cid)->state) ? 0 : 1;
}



static asio::awaitable<int> kill_switch(App& a) {
    CancelAll c = co_await cancel_all(a.rest, a.ledger);
    std::printf("Cancel-all request: HTTP %d in %lld ms.\n", c.http_status, (long long)c.took_ms);
    if (c.left) {
        std::fprintf(stderr, "ORDERS ARE STILL RESTING after the kill switch (%zu); check the demo website.\n", c.left);
        co_return 1;
    }
    if (c.rounds > 1) std::printf("Some were left after the cancel-all and were canceled one by one.\n");
    co_await sync_all(a);
    std::printf("No resting orders left.\n");
    print_status(a);
    co_return 0;
}

static asio::awaitable<int> balance(Rest& rest) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/balance");
    if (!http_ok(r)) co_return 1;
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
    if (!http_ok(r)) co_return 1;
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
    if (!http_ok(r)) co_return 1;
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

// ---- Demo tests: the private feeds and the restart check (feed-test), order groups and the kill switch (group-test)

namespace {

struct Seen {
    int64_t ns = 0;
    std::string line;
};

struct Step {
    std::string name, result, detail;   // result: PASS, FAIL or SKIP
};

std::string ms(int64_t ns) { return std::to_string(ns / 1'000'000) + " ms"; }

// One test: its steps, and every line the accounts logged, with when it arrived.
struct Run {
    std::vector<Step> steps;
    std::vector<Seen> seen;
    int64_t t0 = wall_ns();

    void step(std::string name, bool ok, std::string detail) { add({std::move(name), ok ? "PASS" : "FAIL", std::move(detail)}); }
    void skip(std::string name, std::string why) { add({std::move(name), "SKIP", std::move(why)}); }
    void add(Step s) {
        steps.push_back(std::move(s));
        const Step& b = steps.back();
        std::printf("%s: %s%s%s\n", b.name.c_str(), b.result.c_str(), b.detail.empty() ? "" : " - ", b.detail.c_str());
    }
    int report() const {
        std::printf("\n%-40s %-5s %s\n", "step", "", "detail");
        int failed = 0;
        for (auto& s : steps) {
            std::printf("%-40s %-5s %s\n", s.name.c_str(), s.result.c_str(), s.detail.c_str());
            failed += s.result == "FAIL";
        }
        std::printf("%s\n", failed ? "FAILED" : "All steps passed.");
        return failed ? 1 : 0;
    }
    std::function<void(const std::string&)> logger(const char* who) {
        return [this, who](const std::string& l) {
            seen.push_back({wall_ns(), l});
            std::printf("  %7.3f s  %s  %s\n", (seen.back().ns - t0) / 1e9, who, l.c_str());
        };
    }
    // The first line from index `from` on (and after `after_ns`) that `match` accepts, waiting up to `wait` for it.
    asio::awaitable<std::optional<Seen>> wait(size_t from, std::function<bool(const std::string&)> match, std::chrono::milliseconds wait,
                                              int64_t after_ns = 0) {
        const int64_t deadline = wall_ns() + std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count();
        for (;;) {
            for (size_t k = from; k < seen.size(); ++k)
                if (seen[k].ns > after_ns && match(seen[k].line)) co_return seen[k];
            if (wall_ns() >= deadline) co_return std::nullopt;
            co_await sleep_for(20ms);
        }
    }
    asio::awaitable<std::optional<Seen>> wait_for(size_t from, std::string prefix, std::chrono::milliseconds w = 10s, int64_t after_ns = 0) {
        co_return co_await wait(from, [prefix](const std::string& l) { return l.starts_with(prefix); }, w, after_ns);
    }
    // An order's first update that isn't "resting": canceled, executed, or whatever Kalshi calls it.
    asio::awaitable<std::optional<Seen>> wait_end(size_t from, std::string cid, std::chrono::milliseconds w) {
        co_return co_await wait(
            from, [cid](const std::string& l) { return l.starts_with("order " + cid + " ") && !l.starts_with("order " + cid + " resting"); }, w);
    }
    bool saw(size_t from, const std::string& prefix) const {
        for (size_t k = from; k < seen.size(); ++k)
            if (seen[k].line.starts_with(prefix)) return true;
        return false;
    }
    // A line about one order group, e.g. its "triggered".
    asio::awaitable<std::optional<Seen>> wait_group(size_t from, std::string id, std::string what, std::chrono::milliseconds w = 10s) {
        co_return co_await wait(
            from, [id, what](const std::string& l) { return l.starts_with("order group " + id) && l.find(" " + what) != std::string::npos; }, w);
    }
};

asio::awaitable<void> wait_stopped(const Account& acc) {
    for (int k = 0; k < 200 && !acc.stopped(); ++k) co_await sleep_for(50ms);
}

// The cheapest contract on offer, YES or NO, at 30c or less with at least 4 contracts shown (a take may use a quarter
// of what is shown). NO is bought from YES bids, at 100c minus the bid. The limit allows for the offer moving (`slack`
// cents above it, at most 30c); the order fills at the best price there is.
struct Take {
    Quote q;
    Buy side = Buy::Yes;
    int64_t cents = 0, shown_e2 = 0;
    const char* side_name() const { return side == Buy::Yes ? "YES" : "NO"; }
    int64_t limit(int64_t slack = 3) const { return std::min<int64_t>(30, cents + slack); }
};

// The next event with at least 15 minutes to go: a strike whose YES bid is already 2c or more, so a 1c bid waits
// behind it and doesn't fill, and something to take.
struct Picks {
    std::string event;
    int64_t close_ms = 0;
    std::optional<Quote> behind;
    std::optional<Take> take;   // the cheapest of `takes`
    std::vector<Take> takes;    // everything that can be taken, cheapest first
    std::optional<Quote> cheapest_ask;   // the lowest YES offer, any size
    // Strikes $1,000 to $3,000 above the highest one with a YES bid of 2c or more, with no YES bid and no offer under
    // 3c (an offer far above, e.g. 31c, is fine), lowest first: a 1c bid there is the best bid without crossing, demo
    // bots sell YES at 1c into it late in an event, and nobody buys YES at 99c from a 1c NO bid.
    std::vector<Quote> far;
};

asio::awaitable<std::optional<Picks>> pick(App& a, bool quiet = false) {
    const int64_t now = wall_ns() / 1'000'000'000;
    auto r = co_await a.rest.call(http::verb::get, "/markets?series_ticker=KXBTCD&status=open&limit=1000&min_close_ts=" +
                                                       std::to_string(now + 15 * 60) + "&max_close_ts=" + std::to_string(now + 3 * 3600));
    if (!http_ok(r)) co_return std::nullopt;
    auto qs = parse_markets(r.body, nullptr);
    if (qs.empty()) {
        std::printf("No open hourly KXBTCD markets with 15 minutes or more to go; try again later.\n");
        co_return std::nullopt;
    }
    Picks p;
    p.close_ms = std::min_element(qs.begin(), qs.end(), [](auto& x, auto& y) { return x.close_ms < y.close_ms; })->close_ms;
    std::erase_if(qs, [&](auto& q) { return q.close_ms != p.close_ms || q.status != "active"; });
    for (auto& q : qs) {
        p.event = q.event;
        if (q.bid_e2 && q.yes_bid_e4 >= 200 && (!q.ask_e2 || q.yes_ask_e4 >= 300) && (!p.behind || q.yes_bid_e4 > p.behind->yes_bid_e4)) p.behind = q;
        for (Take t : {Take{q, Buy::Yes, q.yes_ask_e4 / 100, q.ask_e2}, Take{q, Buy::No, 100 - q.yes_bid_e4 / 100, q.bid_e2}})
            if (t.shown_e2 >= 400 && t.cents >= 1 && t.cents <= 30) p.takes.push_back(t);
    }
    std::stable_sort(p.takes.begin(), p.takes.end(), [](auto& x, auto& y) { return x.cents < y.cents; });
    double top = 0;
    for (auto& q : qs) {
        if (q.ask_e2 && (!p.cheapest_ask || q.yes_ask_e4 < p.cheapest_ask->yes_ask_e4)) p.cheapest_ask = q;
        if (q.bid_e2 && q.yes_bid_e4 >= 200) top = std::max(top, q.strike);
    }
    for (auto& q : qs)
        if (top > 0 && !q.bid_e2 && (!q.ask_e2 || q.yes_ask_e4 >= 300) && q.strike >= top + 1000 && q.strike <= top + 3000) p.far.push_back(q);
    std::sort(p.far.begin(), p.far.end(), [](auto& x, auto& y) { return x.strike < y.strike; });
    if (!p.takes.empty()) p.take = p.takes.front();
    if (!quiet) {
        std::printf("Event %s, %lld minutes to the close.\n", p.event.c_str(), (long long)((p.close_ms / 1000 - now) / 60));
        if (p.behind) std::printf("  1c bids on %s (best YES bid %lldc).\n", p.behind->ticker.c_str(), (long long)(p.behind->yes_bid_e4 / 100));
        if (p.take)
            std::printf("  Takes on %s (%s offered at %lldc x %lld).\n", p.take->q.ticker.c_str(), p.take->side_name(), (long long)p.take->cents,
                        (long long)(p.take->shown_e2 / 100));
    }
    co_return p;
}

// Where a 1c bid can rest without filling: a NO bid at 1c (a 99c YES offer) on the highest strike far above the
// money, which nobody buys (the demo bots there sell YES at 1c late in an event, and don't buy at 99c); failing that,
// a YES bid at 1c behind a better one, which a bot selling at 1c could still fill.
struct Spot {
    Quote q;
    Buy side = Buy::No;
    const char* side_name() const { return side == Buy::Yes ? "YES" : "NO"; }
};

std::optional<Spot> safe_spot(const Picks& p) {
    if (!p.far.empty()) return Spot{p.far.back(), Buy::No};
    if (p.behind) return Spot{*p.behind, Buy::Yes};
    return std::nullopt;
}

// One contract through the risk gate and the journal, in `group` if given. Returns the client ID ("" if the risk
// gate refused it) and Kalshi's reply. The cash on the shard is read first unless given.
asio::awaitable<std::pair<std::string, HttpReply>> submit(App& a, const Quote& q, Buy side, int64_t cents, bool rest, const char* why,
                                                          const std::string& group = "", std::optional<int64_t> cash = std::nullopt) {
    if (!cash) cash = co_await shard_cash(a.rest, kxbtcd_shard);
    Intent i = intent_for(q, side, cents, rest, 5, why);
    Verdict v = cash ? demo_check(a, i, a.ledger.orders(), shown_for(q, i), *cash) : Verdict{false, "cash unreadable"};
    if (!v.ok) {
        std::printf("   risk check refused: %s\n", v.why.c_str());
        co_return std::pair<std::string, HttpReply>{"", {}};
    }
    HttpReply reply = co_await send_order(a, i, group);
    co_return std::pair<std::string, HttpReply>{i.client_id, reply};
}

}  // namespace

// The private feeds and the restart check (prerequisite 2). Play money: two 1c bids rested and canceled, one contract
// bought at 30c or less.
static asio::awaitable<int> feed_test(App& a) {
    Run run;
    auto picks = co_await pick(a);
    if (!picks) co_return 1;
    const auto& behind = picks->behind;
    const auto& take = picks->take;

    // 1. The restart procedure: kill switch, connect, subscribe, then the REST rebuild agrees with the journal.
    std::printf("\n1. Start (kill switch, connect, subscribe, check)\n");
    Account acc(a.io, a.tls, a.rest, a.signer, a.ledger, kxbtcd_shard);
    acc.log = run.logger("[account 1]");
    const int64_t s0 = wall_ns();
    const bool ready = co_await acc.start(true);
    run.step("1. start and check", ready, ready ? "ready in " + ms(wall_ns() - s0) : "not ready");
    if (!ready) {
        for (auto& p : acc.problems()) std::printf("   problem: %s\n", p.c_str());
        std::printf("   (Positions or orders the journal doesn't know, such as trades made on the demo website, stop the start.\n"
                    "   Let those markets settle, or close the positions, and run the test again.)\n");
        acc.stop();
        co_await wait_stopped(acc);
        co_return run.report();
    }

    // 2 and 3. A 1c bid: its "resting" and then "canceled" updates come on user_orders.
    if (!behind) {
        run.skip("2. resting order seen", "no strike with a YES bid of 2c or more");
        run.skip("3. cancel seen", "no resting order");
    } else {
        std::printf("\n2. Rest 1 YES at 1c on %s\n", behind->ticker.c_str());
        size_t from = run.seen.size();
        auto [cid, reply] = co_await submit(a, *behind, Buy::Yes, 1, true, "feed-test: resting order");
        auto got = cid.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid + " resting");
        run.step("2. resting order seen", got.has_value(),
                 got ? "REST reply in " + ms(reply.recv_ns - reply.sent_ns) + ", WebSocket update " + ms(got->ns - reply.sent_ns) + " after sending"
                     : cid.empty() ? "not placed" : "no update within 10 s");
        if (got) {
            std::printf("\n3. Cancel it\n");
            const std::string oid = a.ledger.orders().find(cid)->order_id;
            from = run.seen.size();
            a.ledger.cancel_sent(cid, wall_ns());
            auto c = co_await cancel_order(a.rest, oid, behind->ticker);
            if (!http_ok(c)) std::printf("   cancel reply: HTTP %d %s %s\n", c.status, c.error.c_str(), c.body.substr(0, 300).c_str());
            auto gone = co_await run.wait_for(from, "order " + cid + " canceled");
            run.step("3. cancel seen", gone && http_ok(c),
                     "HTTP " + std::to_string(c.status) + " in " + ms(c.recv_ns - c.sent_ns) +
                         (gone ? ", WebSocket update " + ms(gone->ns - c.sent_ns) + " after sending" : ", no update within 10 s"));
        } else run.skip("3. cancel seen", "no resting order");
    }

    // 4. A take: the fill on `fill` and the new position on market_positions.
    std::string taken_ticker;
    if (!take) {
        run.skip("4. fill and position seen", "nothing offered at 30c or less with 4 or more contracts shown");
    } else {
        std::printf("\n4. Take 1 %s at up to %lldc on %s\n", take->side_name(), (long long)take->limit(), take->q.ticker.c_str());
        size_t from = run.seen.size();
        auto [cid, reply] = co_await submit(a, take->q, take->side, take->limit(), false, "feed-test: take");
        const Order* o = cid.empty() ? nullptr : a.ledger.orders().find(cid);
        if (!o) run.step("4. fill and position seen", false, "not placed");
        else if (o->filled_e2 == 0) run.skip("4. fill and position seen", "the offer was gone before the order arrived (nothing bought)");
        else {
            auto fill = co_await run.wait_for(from, "fill " + cid);
            auto pos = co_await run.wait_for(from, "position " + take->q.ticker);
            taken_ticker = take->q.ticker;
            run.step("4. fill and position seen", fill && pos,
                     std::string(fill ? "fill " + ms(fill->ns - reply.sent_ns) : "no fill message") + ", " +
                         (pos ? "position " + ms(pos->ns - reply.sent_ns) : "no position message") + " after sending");
        }
    }

    // 5. The REST rebuild agrees with what the feeds put in the journal.
    std::printf("\n5. Check the journal against Kalshi\n");
    co_await sleep_for(1s);
    co_await acc.check();
    auto diffs = acc.state().compare(wall_ns() / 1'000'000'000);
    std::string held;
    if (!taken_ticker.empty()) {
        auto mine = acc.state().journal_positions();
        auto it = acc.state().positions().find(taken_ticker);
        held = "journal " + money::count_str(mine.count(taken_ticker) ? mine[taken_ticker] : 0) + ", Kalshi " +
               money::count_str(it == acc.state().positions().end() ? 0 : it->second.position_e2) + " on " + taken_ticker;
    }
    run.step("5. journal agrees with Kalshi", diffs.empty() && acc.problems().empty() && acc.ready(),
             diffs.empty() ? (held.empty() ? "no differences" : held) : diffs[0]);

    // 6. A restart with an order resting: the new process's kill switch cancels it, and the journal records that.
    if (!behind) {
        run.skip("6. restart cancels a resting order", "no strike with a YES bid of 2c or more");
    } else {
        std::printf("\n6. Restart with an order resting\n");
        size_t from = run.seen.size();
        auto [cid, reply] = co_await submit(a, *behind, Buy::Yes, 1, true, "feed-test: left resting for the restart");
        auto got = cid.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid + " resting");
        acc.stop();
        co_await wait_stopped(acc);
        if (!got) run.skip("6. restart cancels a resting order", "the order was not seen resting");
        else {
            Ledger second(a.journal);   // as a new process would: the journal replayed from disk
            Account again(a.io, a.tls, a.rest, a.signer, second, kxbtcd_shard);
            again.log = run.logger("[account 2]");
            const bool ok = co_await again.start(true);
            const Order* o = second.orders().find(cid);
            const bool canceled = o && o->state == State::Canceled;
            run.step("6. restart cancels a resting order", ok && canceled,
                     std::string(canceled ? "canceled" : "not canceled (" + std::string(o ? state_name(o->state) : "missing") + ")") +
                         (ok ? ", account ready" : ", account not ready"));
            again.stop();
            co_await wait_stopped(again);
        }
    }
    if (!acc.stopped()) {
        acc.stop();
        co_await wait_stopped(acc);
    }
    co_return run.report();
}

// Order groups and the kill switch (prerequisite 3). Play money: 1c bids that don't fill, and two contracts bought
// at 30c or less to trip a group.
static asio::awaitable<int> group_test(App& a) {
    Run run;
    auto picks = co_await pick(a);
    if (!picks) co_return 1;
    if (!picks->behind) {
        std::printf("The demo book is too thin right now (no strike with a YES bid of 2c or more); try again in a few minutes.\n");
        co_return 1;
    }
    const Quote q = *picks->behind;
    const std::string event = picks->event;
    auto listed_in = [&](const std::string& gid, const std::string& oid) -> asio::awaitable<bool> {
        for (int k = 0; k < 5; ++k) {   // Kalshi's reads can lag a moment behind
            auto g = co_await get_group(a.rest, gid);
            if (g && std::find(g->orders.begin(), g->orders.end(), oid) != g->orders.end()) co_return true;
            co_await sleep_for(300ms);
        }
        co_return false;
    };
    auto group_state = [&](const std::string& gid, bool want_triggered) -> asio::awaitable<std::optional<OrderGroup>> {
        std::optional<OrderGroup> g;
        for (int k = 0; k < 5; ++k) {
            g = co_await get_group(a.rest, gid);
            if (g && g->triggered == want_triggered) break;
            co_await sleep_for(300ms);
        }
        co_return g;
    };
    auto order_id = [&](const std::string& cid) { return cid.empty() ? std::string() : a.ledger.orders().find(cid)->order_id; };

    // 1. The restart procedure, which now also triggers and deletes old order groups.
    std::printf("\n1. Start (kill switch, old order groups deleted, connect, subscribe, check)\n");
    Account acc(a.io, a.tls, a.rest, a.signer, a.ledger, kxbtcd_shard);
    acc.log = run.logger("[account 1]");
    const bool ready = co_await acc.start(true);
    run.step("1. start", ready, ready ? "ready, subscribed to order_group_updates too" : "not ready");
    if (!ready) {
        for (auto& p : acc.problems()) std::printf("   problem: %s\n", p.c_str());
        acc.stop();
        co_await wait_stopped(acc);
        co_return run.report();
    }

    // 2. The event's group: made on first use, announced on order_group_updates, limit 1 contract at Kalshi.
    std::printf("\n2. Make the order group for %s\n", event.c_str());
    size_t from = run.seen.size();
    const int64_t made_at = wall_ns();
    const auto gid = co_await acc.group_for(event);
    const auto again = gid ? co_await acc.group_for(event) : std::nullopt;
    auto created = gid ? co_await run.wait_group(from, *gid, "created") : std::nullopt;
    auto g = gid ? co_await group_state(*gid, false) : std::nullopt;
    run.step("2. group made", gid && again == gid && created && g && g->limit_e2 == 100 && !g->triggered,
             !gid ? "not made"
                  : std::string(created ? "announced " + ms(created->ns - made_at) + " after asking" : "no announcement") +
                        (g ? ", Kalshi: limit " + money::count_str(g->limit_e2) + (g->triggered ? ", triggered" : ", not triggered") : ", not found") +
                        (again == gid ? "" : ", a second group made"));
    if (!gid) {
        acc.stop();
        co_await wait_stopped(acc);
        co_return run.report();
    }

    // 3. A 1c bid in the group rests, and Kalshi lists it in the group.
    std::printf("\n3. Rest 1 YES at 1c on %s in the group\n", q.ticker.c_str());
    from = run.seen.size();
    auto [c1, r1] = co_await submit(a, q, Buy::Yes, 1, true, "group-test: in the group", *gid);
    auto rest1 = c1.empty() ? std::nullopt : co_await run.wait_for(from, "order " + c1 + " resting");
    const bool listed1 = rest1 && co_await listed_in(*gid, order_id(c1));
    run.step("3. order rests in the group", rest1 && listed1, !rest1 ? "not resting" : listed1 ? "resting, listed in the group" : "resting, but not listed in the group");

    // 4. Triggered by hand: Kalshi cancels the group's orders and says so; the account stops being ready.
    std::printf("\n4. Trigger the group by hand\n");
    from = run.seen.size();
    auto t = co_await trigger_group(a.rest, *gid, kxbtcd_shard);
    auto trig = co_await run.wait_group(from, *gid, "triggered");
    auto gone1 = rest1 ? co_await run.wait_for(from, "order " + c1 + " canceled") : std::nullopt;
    run.step("4. trigger cancels the group's orders", http_ok(t) && trig && (!rest1 || gone1) && !acc.ready(),
             "HTTP " + std::to_string(t.status) + " in " + ms(t.recv_ns - t.sent_ns) +
                 (trig ? ", trigger seen after " + ms(trig->ns - t.sent_ns) : ", no trigger seen") +
                 (!rest1 ? "" : gone1 ? ", order canceled after " + ms(gone1->ns - t.sent_ns) : ", order not canceled") +
                 (acc.ready() ? ", account still ready" : ", account not ready"));

    // 5. A new order in a triggered group is refused.
    std::printf("\n5. Try another 1c bid in the triggered group\n");
    auto [c2, r2] = co_await submit(a, q, Buy::Yes, 1, true, "group-test: into a triggered group", *gid);
    const Order* o2 = c2.empty() ? nullptr : a.ledger.orders().find(c2);
    const bool refused = o2 && o2->state == State::Rejected;
    run.step("5. triggered group refuses orders", refused,
             !o2 ? "not sent" : refused ? "HTTP " + std::to_string(r2.status) + ": " + o2->note : std::string("accepted (") + state_name(o2->state) + ")");
    if (o2 && !refused && !o2->order_id.empty()) co_await cancel_order(a.rest, o2->order_id, q.ticker);

    // 6. A reset lets orders in again, but the account stays unfit to trade until a person restarts the engine.
    std::printf("\n6. Reset the group\n");
    from = run.seen.size();
    auto rs = co_await reset_group(a.rest, *gid, kxbtcd_shard);
    auto reset_seen = co_await run.wait_group(from, *gid, "reset");
    auto [c3, r3] = co_await submit(a, q, Buy::Yes, 1, true, "group-test: after the reset", *gid);
    auto rest3 = c3.empty() ? std::nullopt : co_await run.wait_for(from, "order " + c3 + " resting");
    run.step("6. reset lets orders in; the halt stays", http_ok(rs) && reset_seen && rest3 && !acc.ready(),
             "HTTP " + std::to_string(rs.status) + (reset_seen ? ", reset seen" : ", no reset seen") +
                 (rest3 ? ", new order resting" : ", new order not resting") + (acc.ready() ? ", account ready (wrong)" : ", account still not ready"));

    // 7. Fills over the limit trip the group by themselves: with a 1c bid resting in it, take one contract (within
    // the limit), then a second inside Kalshi's window (3 s on demo, 15 s in production). The takes go out back to
    // back, on different strikes when possible (one group covers the whole event), since a demo market maker often
    // reprices an offer just after it is hit. The demo book moves a lot, so a pair that doesn't both fill is tried
    // again with fresh prices, up to 3 times (the risk gate's $1 per event still bounds the cost).
    std::printf("\n7. Two 1-contract takes in the group, back to back\n");
    if (!rest3) run.skip("7. fills over the limit trip the group", "no order resting in the group");
    else {
        std::optional<Seen> trip, gone3;
        bool early = false;
        int tries = 0;
        int64_t bought = 0, pair_ms = 0;
        for (int attempt = 1; attempt <= 3 && !trip; ++attempt) {
            auto fresh = co_await pick(a, true);
            auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
            if (!fresh || !fresh->take || !cash) break;
            ++tries;
            const Take& ta = fresh->takes[0];
            const Take& tb = [&]() -> const Take& {
                for (auto& t : fresh->takes)
                    if (t.q.ticker != ta.q.ticker) return t;
                return ta;
            }();
            std::printf("   try %d:", attempt);
            for (const Take* t : {&ta, &tb})
                std::printf("  %s up to %lldc on %s (offered at %lldc)", t->side_name(), (long long)t->limit(10), t->q.ticker.c_str(), (long long)t->cents);
            std::printf("\n");
            from = run.seen.size();
            auto [t1, rt1] = co_await submit(a, ta.q, ta.side, ta.limit(10), false, "group-test: take 1 of 2", *gid, cash);
            auto [t2, rt2] = co_await submit(a, tb.q, tb.side, tb.limit(10), false, "group-test: take 2 of 2", *gid, cash);
            const Order* f1 = t1.empty() ? nullptr : a.ledger.orders().find(t1);
            const Order* f2 = t2.empty() ? nullptr : a.ledger.orders().find(t2);
            const int64_t filled = (f1 ? f1->filled_e2 : 0) + (f2 ? f2->filled_e2 : 0);
            bought += filled;
            pair_ms = (rt2.sent_ns - rt1.sent_ns) / 1'000'000;
            trip = co_await run.wait_group(from, *gid, "triggered", filled >= 200 ? 10s : 3s);
            if (trip) {
                early = !t2.empty() && trip->ns < rt2.sent_ns;   // tripped by the first contract alone
                gone3 = co_await run.wait_for(from, "order " + c3 + " canceled");
            }
            for (auto [o, t] : {std::pair{f1, &ta}, std::pair{f2, &tb}})
                if (o && o->filled_e2 == 0)
                    if (auto now = co_await market(a.rest, t->q.ticker))
                        std::printf("   %s missed: %s now offered at %lldc x %lld\n", o->intent.client_id.c_str(), t->q.ticker.c_str(),
                                    (long long)((t->side == Buy::Yes ? now->yes_ask_e4 : 10000 - now->yes_bid_e4) / 100),
                                    (long long)((t->side == Buy::Yes ? now->ask_e2 : now->bid_e2) / 100));
            if (!t1.size() || !t2.size()) break;   // the risk gate refused: stop spending
        }
        std::printf("   %d replies refused for rate so far, %lld ms spent waiting to retry reads\n", a.rest.rate_limited(),
                    (long long)a.rest.rate_wait_ms());
        if (!tries) run.skip("7. fills over the limit trip the group", "nothing offered at 30c or less with 4 or more contracts shown");
        else if (!trip)
            run.skip("7. fills over the limit trip the group", "the offers moved away; " + money::count_str(bought) + " bought in " +
                                                                std::to_string(tries) + (tries == 1 ? " try" : " tries"));
        else
            run.step("7. fills over the limit trip the group", gone3 && !early,
                     money::count_str(bought) + " bought; the pair sent " + std::to_string(pair_ms) + " ms apart" +
                         (early ? ", tripped by the first contract alone" : ", tripped after the second") +
                         (gone3 ? ", the resting bid canceled" : ", the resting bid not canceled"));
    }

    // 8. The kill switch while running: Cancel All, then every group triggered, nothing left resting, account halted.
    std::printf("\n8. The kill switch, with an order resting in a fresh group\n");
    auto cg = co_await create_group(a.rest, 1, kxbtcd_shard);
    const std::string gid2 = http_ok(cg) ? parse_order_group_created(cg.body) : "";
    from = run.seen.size();
    auto [c4, r4] = gid2.empty() ? std::pair<std::string, HttpReply>{} : co_await submit(a, q, Buy::Yes, 1, true, "group-test: for the kill switch", gid2);
    auto rest4 = c4.empty() ? std::nullopt : co_await run.wait_for(from, "order " + c4 + " resting");
    if (!rest4) run.skip("8. kill switch", gid2.empty() ? "no group made (HTTP " + std::to_string(cg.status) + ")" : "the order did not rest");
    else {
        from = run.seen.size();
        const CancelAll c = co_await acc.kill("group-test");
        auto gone4 = co_await run.wait_for(from, "order " + c4 + " canceled");
        auto trig4 = co_await run.wait_group(from, gid2, "triggered");
        auto left = co_await resting_at_kalshi(a.rest);
        run.step("8. kill switch", c.left == 0 && left.empty() && c.groups_triggered >= 1 && c.group_error.empty() && gone4 && trig4 && !acc.ready(),
                 "cancel-all " + std::to_string(c.took_ms) + " ms, " + std::to_string(c.groups_triggered) + " groups triggered, " +
                     std::to_string(left.size()) + " orders resting" + (gone4 ? ", order canceled" : ", order not seen canceled") +
                     (trig4 ? ", trigger seen" : ", no trigger seen") + (c.group_error.empty() ? "" : ", " + c.group_error));
    }

    // 9. A restart (a person's decision) deletes the old groups and clears the halt.
    std::printf("\n9. Restart\n");
    acc.stop();
    co_await wait_stopped(acc);
    {
        Ledger second(a.journal);
        Account next(a.io, a.tls, a.rest, a.signer, second, kxbtcd_shard);
        next.log = run.logger("[account 2]");
        const bool ok = co_await next.start(true);
        std::vector<OrderGroup> groups;
        for (int k = 0; k < 5; ++k) {
            groups = co_await list_groups(a.rest);
            if (groups.empty()) break;
            co_await sleep_for(300ms);
        }
        run.step("9. restart deletes old groups; ready", ok && groups.empty(),
                 std::string(ok ? "ready" : "not ready") + ", " + std::to_string(groups.size()) + " order groups left");
        next.stop();
        co_await wait_stopped(next);
    }
    co_return run.report();
}

// How many orders Kalshi lists on `ticker` with this client ID, any status (with `live_only`, only those that rested or
// filled: not canceled with nothing filled); -1 if unreadable. Kalshi's reads can lag a moment behind, so with
// `at_least` it asks again (up to 5 times) until it sees that many.
static asio::awaitable<int> count_by_client_id(Rest& rest, const std::string& ticker, const std::string& cid, int at_least = 0,
                                               bool live_only = false) {
    int n = 0;
    for (int k = 0; k < 5; ++k) {
        n = 0;
        std::string cursor;
        do {
            auto r = co_await rest.call(http::verb::get, "/portfolio/orders?limit=200&ticker=" + ticker + (cursor.empty() ? "" : "&cursor=" + cursor));
            if (!http_ok(r)) co_return -1;
            for (auto& u : parse_orders_list(r.body, &cursor)) n += u.client_order_id == cid && (!live_only || u.status != "canceled" || u.fill_e2 > 0);
        } while (!cursor.empty());
        if (n >= at_least) break;
        co_await sleep_for(300ms);
    }
    co_return n;
}

static std::string seconds(double s) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f s", s);
    return b;
}

// Cancels one of our orders through the journal and waits for Kalshi's word on it.
static asio::awaitable<void> cancel_ours(App& a, Run& run, const std::string& cid) {
    const Order* o = cid.empty() ? nullptr : a.ledger.orders().find(cid);
    if (!o || terminal(o->state) || o->order_id.empty()) co_return;
    const size_t from = run.seen.size();
    const std::string oid = o->order_id, ticker = o->intent.ticker;
    a.ledger.cancel_sent(cid, wall_ns());
    co_await cancel_order(a.rest, oid, ticker);
    if (!co_await run.wait_end(from, cid, 5s)) co_await refresh(a.rest, a.ledger, cid);
}

// The demo tests of TRADING-MECHANISM Section 11 that can run at any time (prerequisite 5). Play money: 1c bids, of
// which the cancel race lets demo bots fill a few, at 1c each.
static asio::awaitable<int> demo_tests(App& a) {
    Run run;
    auto picks = co_await pick(a);
    if (!picks) co_return 1;
    const auto spot = safe_spot(*picks);
    if (!spot) {
        std::printf("The demo book is too thin right now (no strike with a YES bid of 2c or more); try again in a few minutes.\n");
        co_return 1;
    }
    const Quote q = spot->q;
    std::printf("  Orders that should rest: 1c %s bids on %s.\n", spot->side_name(), q.ticker.c_str());
    const std::string bogus = "00000000-0000-4000-8000-000000000000";   // an order ID that doesn't exist
    auto now_s = [] { return wall_ns() / 1'000'000'000; };
    auto rest_one = [&](const Quote& m, Buy side, int64_t expire_s, const char* why) -> asio::awaitable<std::pair<std::string, HttpReply>> {
        auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
        Intent i = intent_for(m, side, 1, true, 5, why);
        if (expire_s) i.expire_s = expire_s;
        Verdict v = cash ? demo_check(a, i, a.ledger.orders(), 0, *cash) : Verdict{false, "cash unreadable"};
        if (!v.ok) {
            std::printf("   risk check refused: %s\n", v.why.c_str());
            co_return std::pair<std::string, HttpReply>{"", {}};
        }
        HttpReply r = co_await send_order(a, i);
        co_return std::pair<std::string, HttpReply>{i.client_id, r};
    };

    // 1. The restart procedure.
    std::printf("\n1. Start\n");
    Account acc(a.io, a.tls, a.rest, a.signer, a.ledger, kxbtcd_shard);
    acc.log = run.logger("[account]");
    const bool ready = co_await acc.start(true);
    run.step("1. start", ready, ready ? "ready" : "not ready");
    if (!ready) {
        for (auto& p : acc.problems()) std::printf("   problem: %s\n", p.c_str());
        acc.stop();
        co_await wait_stopped(acc);
        co_return run.report();
    }

    // 2. A post-only order that would cross the offer is refused, and nothing rests. Kalshi's WebSocket may report it
    // canceled a few milliseconds before the refusal arrives; that is the same outcome.
    const char* s2 = "2. post-only order crossing is refused";
    // The book is read again just before, and the bid is 5c over the offer, since demo offers move within seconds.
    auto fresh2 = picks->cheapest_ask ? co_await market(a.rest, picks->cheapest_ask->ticker) : std::nullopt;
    if (!fresh2 || !fresh2->ask_e2) run.skip(s2, "no YES offer on the book");
    else {
        const Quote& c = *fresh2;
        const int64_t bid = std::min<int64_t>(99, c.yes_ask_e4 / 100 + 5);
        std::printf("\n2. Post-only YES bid at %lldc, over the best offer of %lldc on %s\n", (long long)bid, (long long)(c.yes_ask_e4 / 100),
                    c.ticker.c_str());
        const size_t from = run.seen.size();
        auto [cid, r] = co_await submit(a, c, Buy::Yes, bid, true, "demo-tests: crosses the offer");
        const Order* o = cid.empty() ? nullptr : a.ledger.orders().find(cid);
        const bool canceled_first =
            o && o->state == State::Canceled && o->filled_e2 == 0 && r.status == 400 && !run.saw(from, "order " + cid + " resting");
        if (!o) run.skip(s2, "the risk check refused it");
        else if (o->state == State::Rejected || canceled_first) {
            const int n = co_await count_by_client_id(a.rest, c.ticker, cid, 0, true);
            run.step(s2, n == 0,
                     "HTTP " + std::to_string(r.status) + ": " + o->note + (canceled_first ? " (the WebSocket said canceled first)" : "") +
                         (n == 0 ? "; it never rested or filled" : "; but Kalshi has it resting or filled"));
        } else {
            auto now = co_await market(a.rest, c.ticker);
            const bool still_crossing = now && now->ask_e2 && now->yes_ask_e4 <= bid * 100;
            co_await cancel_ours(a, run, cid);
            if (still_crossing) run.step(s2, false, std::string("accepted (") + state_name(o->state) + ") although it crossed the offer");
            else run.skip(s2, "the offer moved away before the order arrived");
        }
    }

    // 3. Expiry: Kalshi removes a resting order at its expiration time.
    std::printf("\n3. A 1c %s bid on %s that expires in 12 seconds\n", spot->side_name(), q.ticker.c_str());
    {
        size_t from = run.seen.size();
        const int64_t expiry = now_s() + 12;
        auto [cid, r] = co_await rest_one(q, spot->side, expiry, "demo-tests: expires");
        auto resting = cid.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid + " resting");
        auto end = resting ? co_await run.wait_end(from, cid, 40s) : std::nullopt;
        if (!resting) run.skip("3. order expires on time", cid.empty() ? "not placed" : "not seen resting");
        else {
            const double late = end ? (end->ns - expiry * 1'000'000'000) / 1e9 : 0;
            const std::string what = end ? end->line.substr(("order " + cid + " ").size(), end->line.find(',') - ("order " + cid + " ").size()) : "";
            const Order* o = a.ledger.orders().find(cid);
            const std::string part = o->filled_e2 > 0 ? " (after a partial fill of " + money::count_str(o->filled_e2) + ")" : "";
            if (end && o->state == State::Filled) run.skip("3. order expires on time", "filled before its expiry time");
            else
                run.step("3. order expires on time", end && o->state == State::Canceled && late > -1.0 && late < 5.0,
                         end ? "Kalshi reported it " + what + " " + seconds(late) + " after its expiry time" + part : "still resting 40 s later");
            if (!end) co_await cancel_ours(a, run, cid);
        }
    }

    // 4. A reply that never comes: the order is looked up, never sent again. A 30 ms limit on the reply cuts it off
    // (a round trip takes about 85 ms) after the request has gone out on an open connection.
    std::printf("\n4. An order whose reply is cut off\n");
    {
        const char* s4 = "4. unanswered order looked up, not resent";
        co_await cancel_order(a.rest, bogus, q.ticker);   // opens a connection to the write host (404; costs 2 write tokens)
        auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
        Intent i = intent_for(q, spot->side, 1, true, 5, "demo-tests: reply cut off");
        Verdict v = cash ? demo_check(a, i, a.ledger.orders(), 0, *cash) : Verdict{false, "cash unreadable"};
        if (!v.ok) run.skip(s4, "risk check refused: " + v.why);
        else {
            const std::string cid = i.client_id;
            a.ledger.add(i, wall_ns());
            a.ledger.sent(cid, wall_ns());
            const auto saved = a.rest.timeout();
            a.rest.set_timeout(30ms);
            auto r = co_await a.rest.call(http::verb::post, "/portfolio/events/orders", create_order_body(i));
            a.rest.set_timeout(saved);
            Reply rep = classify(r.status, r.body);
            if (rep.kind != Reply::Unknown) {
                if (auto c = rep.kind == Reply::Accepted ? parse_created(r.body) : std::nullopt) a.ledger.created(cid, c->order_id, c->fill_e2, c->remaining_e2, wall_ns());
                else a.ledger.rejected(cid, rep.code.empty() ? "HTTP " + std::to_string(r.status) : rep.code, wall_ns());
                co_await cancel_ours(a, run, cid);
                run.skip(s4, "the reply came within 30 ms (HTTP " + std::to_string(r.status) + ")");
            } else {
                a.ledger.unknown(cid, wall_ns());
                const int64_t t0 = wall_ns();
                // The WebSocket may settle it first; otherwise look it up every 2 s, for up to 75 s (after a minute
                // without it, refresh concludes it never reached Kalshi).
                while (a.ledger.orders().find(cid)->state == State::Unknown && wall_ns() - t0 < 75'000'000'000) {
                    co_await sleep_for(500ms);
                    if (a.ledger.orders().find(cid)->state == State::Unknown && (wall_ns() - t0) % 2'000'000'000 < 500'000'000)
                        co_await refresh(a.rest, a.ledger, cid);
                }
                const Order* o = a.ledger.orders().find(cid);
                const bool placed = o->state == State::Resting || o->state == State::Filled || o->filled_e2 > 0;
                const int n = co_await count_by_client_id(a.rest, q.ticker, cid, placed ? 1 : 0);
                run.step(s4, (placed && n == 1) || (o->state == State::Rejected && n == 0),
                         "no reply (" + (r.error.empty() ? std::string("cut off") : r.error.substr(0, r.error.find(" ["))) + "); " +
                             (placed ? std::string("found ") + state_name(o->state) + " " + ms(o->updated_ns - t0) + " later"
                                     : o->state == State::Rejected ? "Kalshi never had it" : std::string("left ") + state_name(o->state)) +
                             "; " + std::to_string(n) + " order(s) at Kalshi with its client ID");
                co_await cancel_ours(a, run, cid);
            }
        }
    }

    // 5. The same client order ID sent twice: Kalshi refuses the second, and only one order exists.
    std::printf("\n5. The same order sent twice\n");
    {
        size_t from = run.seen.size();
        auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
        Intent i = intent_for(q, spot->side, 1, true, 5, "demo-tests: sent twice");
        Verdict v = cash ? demo_check(a, i, a.ledger.orders(), 0, *cash) : Verdict{false, "cash unreadable"};
        if (!v.ok) run.skip("5. duplicate client ID refused", "risk check refused: " + v.why);
        else {
            co_await send_order(a, i);
            auto resting = co_await run.wait_for(from, "order " + i.client_id + " resting");
            // The engine never does this (the journal sends each order once); Kalshi is the second line of defense.
            auto r2 = co_await a.rest.call(http::verb::post, "/portfolio/events/orders", create_order_body(i));
            Reply rep2 = classify(r2.status, r2.body);
            const int n = co_await count_by_client_id(a.rest, q.ticker, i.client_id, 1);
            run.step("5. duplicate client ID refused", resting && rep2.kind != Reply::Accepted && n == 1,
                     std::string(resting ? "first resting" : "first not seen resting") + "; second: HTTP " + std::to_string(r2.status) + " " +
                         rep2.code + (rep2.detail.empty() ? "" : " (" + rep2.detail + ")") + "; " + std::to_string(n) + " order(s) with its client ID");
            co_await cancel_ours(a, run, i.client_id);
            if (rep2.kind == Reply::Accepted)
                if (auto c = parse_created(r2.body)) co_await cancel_order(a.rest, c->order_id, q.ticker);
        }
    }

    // 6. A dropped connection: an update missed while it was down is found by the check after reconnecting (these
    // channels can't show a gap).
    std::printf("\n6. Drop the connection and cancel an order while it is down\n");
    {
        const char* s6 = "6. update missed while disconnected is found";
        size_t from = run.seen.size();
        auto [cid, r] = co_await rest_one(q, spot->side, 0, "demo-tests: canceled while disconnected");
        auto resting = cid.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid + " resting");
        if (!resting) run.skip(s6, "not resting");
        else {
            from = run.seen.size();
            acc.drop_connection("demo-tests: dropped on purpose");
            auto down = co_await run.wait_for(from, "disconnected", 3s);
            // Canceled at Kalshi without telling the journal, as if the cancel came from elsewhere.
            auto c = co_await cancel_order(a.rest, a.ledger.orders().find(cid)->order_id, q.ticker);
            auto back = co_await run.wait_for(from, "subscribed to order_group_updates", 15s);
            auto checked = back ? co_await run.wait_for(from, "check:", 15s, back->ns) : std::nullopt;
            const bool missed = !run.saw(from, "order " + cid + " canceled");
            const Order* o = a.ledger.orders().find(cid);
            if (o->filled_e2 > 0) run.skip(s6, std::string("a fill came first (") + state_name(o->state) + ")");
            else if (!missed) run.skip(s6, "the cancel's update came on the new connection, so nothing was missed");
            else
                run.step(s6, down && http_ok(c) && back && checked && o->state == State::Canceled && acc.ready(),
                         std::string(back ? "back " + ms(back->ns - down->ns) + " after dropping" : "not back") + "; the update never came; " +
                             (checked ? "the check after reconnecting recorded it " + std::string(state_name(o->state)) : "no check after reconnecting") +
                             (acc.ready() ? "; ready" : "; not ready"));
            if (!terminal(o->state)) co_await cancel_ours(a, run, cid);
        }
    }

    // 7. A cancel racing a fill: 1c YES bids on strikes far above the money with no bid, which demo bots sell into late in
    // an event's life (from about 20 minutes before the close; their fills come 0.3 to 1.3 s after the order), each
    // canceled after a delay spread over 0.25 to 1.5 s, until a cancel and a fill cross: the fill lands after the
    // cancel was sent, or before its update reached us. Every outcome must leave the journal agreeing with Kalshi.
    std::printf("\n7. Cancels racing fills\n");
    {
        const char* s7 = "7. cancel racing a fill";
        if (picks->far.empty()) run.skip(s7, "no strikes far above the money without a bid");
        else {
            int canceled = 0, filled_first = 0, partial = 0, crossed = 0, tries = 0;
            std::vector<std::string> wrong;
            std::string cross;
            while (tries < 40 && !crossed) {
                const int64_t delay = 250 + (int64_t(tries) * 370) % 1250;
                ++tries;
                const Quote& f = picks->far[(tries - 1) % picks->far.size()];
                size_t from = run.seen.size();
                auto [cid, r] = co_await rest_one(f, Buy::Yes, 0, "demo-tests: cancel race");
                if (cid.empty()) break;
                const int64_t wait_ms = std::max<int64_t>(0, delay - (wall_ns() - r.sent_ns) / 1'000'000);
                auto early = co_await run.wait_for(from, "order " + cid + " executed", std::chrono::milliseconds(wait_ms));
                std::string outcome;
                if (early) {
                    ++filled_first;
                    outcome = "filled " + ms(early->ns - r.sent_ns) + " after sending, before the cancel";
                } else {
                    const Order* o = a.ledger.orders().find(cid);
                    if (o->order_id.empty() || terminal(o->state)) {
                        wrong.push_back(cid + " " + state_name(o->state) + " before its cancel");
                        break;
                    }
                    const std::string oid = o->order_id;
                    a.ledger.cancel_sent(cid, wall_ns());
                    const int64_t sent = wall_ns();
                    auto c = co_await cancel_order(a.rest, oid, f.ticker);
                    auto end = co_await run.wait_end(from, cid, 5s);
                    if (!end) co_await refresh(a.rest, a.ledger, cid);
                    o = a.ledger.orders().find(cid);
                    if (o->state == State::Filled) {
                        ++crossed;
                        outcome = "CROSSED: filled although the cancel was on its way";
                        cross = "cancel answered HTTP " + std::to_string(c.status) + ", the fill reported " +
                                (end ? ms(end->ns - sent) + " after the cancel was sent" : std::string("only by the lookup"));
                    } else if (o->state == State::Canceled && o->filled_e2 > 0) {
                        ++partial;
                        outcome = "partly filled (" + money::count_str(o->filled_e2) + "), the rest canceled";
                    } else if (o->state == State::Canceled) {
                        ++canceled;
                        outcome = "canceled";
                    } else wrong.push_back(cid + " left " + state_name(o->state));
                }
                // Kalshi's record of the order and its fills must match the journal. Its reads lag a moment behind
                // the WebSocket (an order just filled can still read as resting), so it asks again before deciding.
                std::string disagree;
                for (int k = 0; k < 5; ++k) {
                    if (k) co_await sleep_for(300ms);
                    const Order* o = a.ledger.orders().find(cid);
                    if (o->filled_e2 > 0 && o->fill_sum_e2 < o->filled_e2 && !co_await run.wait_for(from, "fill " + cid, 1s))
                        co_await sync_fills(a.rest, a.ledger);
                    auto k2 = co_await a.rest.call(http::verb::get, "/portfolio/orders/" + o->order_id);
                    auto ko = http_ok(k2) ? parse_order(k2.body) : std::nullopt;
                    const char* expect = o->state == State::Filled ? "executed" : o->state == State::Canceled ? "canceled" : "?";
                    disagree.clear();
                    if (!ko) disagree = cid + ": Kalshi's record could not be read";
                    else if (ko->status != expect || ko->fill_e2 != o->filled_e2)
                        disagree = cid + ": Kalshi says " + ko->status + " with " + money::count_str(ko->fill_e2) + " filled, the journal " +
                                   state_name(o->state) + " with " + money::count_str(o->filled_e2);
                    else if (o->fill_sum_e2 != o->filled_e2)
                        disagree = cid + ": the fills add up to " + money::count_str(o->fill_sum_e2) + " of " + money::count_str(o->filled_e2);
                    if (disagree.empty()) break;
                }
                if (!disagree.empty()) wrong.push_back(disagree);
                std::printf("   try %d on %s, cancel due after %lld ms: %s\n", tries, f.ticker.c_str(), (long long)delay,
                            outcome.empty() ? "?" : outcome.c_str());
            }
            const std::string counts = std::to_string(tries) + " tries: " + std::to_string(canceled) + " canceled, " + std::to_string(filled_first) +
                                       " filled before the cancel, " + std::to_string(partial) + " partly filled, " + std::to_string(crossed) +
                                       " crossed";
            if (!wrong.empty()) run.step(s7, false, counts + "; " + wrong[0]);
            else if (!crossed) run.skip(s7, "no crossing caught in " + counts + " (all agreed with Kalshi)");
            else run.step(s7, true, counts + "; " + cross + "; the journal shows it filled, as Kalshi does");
        }
    }

    // 8. The rate limit: a burst of cancels for an order that doesn't exist (2 write tokens each, from a budget of
    // 100 a second) uses up the write budget; an order sent during it is refused for rate (HTTP 429), recorded as
    // refused rather than unknown, and not resent. 20 connections are opened first, then each sends cancels back to
    // back (about 12 a second each), so the burst runs at several times the budget.
    std::printf("\n8. A burst of cancels to use up the write budget, with an order sent during it\n");
    {
        const char* s8 = "8. order refused for rate is recorded";
        auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
        const int workers = 20, each = 10, burst = workers * each;
        int done = 0, refused = 0, warm = 0;
        std::string code429;
        // Open the write connections with one cancel each, all at once, then wait a second for the budget to refill.
        for (int k = 0; k < workers; ++k)
            asio::co_spawn(
                a.io, [&]() -> asio::awaitable<void> {
                    co_await cancel_order(a.rest, bogus, q.ticker);
                    ++warm;
                },
                asio::detached);
        while (warm < workers) co_await sleep_for(20ms);
        co_await sleep_for(1s);
        for (int k = 0; k < workers; ++k)
            asio::co_spawn(
                a.io,
                [&]() -> asio::awaitable<void> {
                    for (int j = 0; j < each; ++j) {
                        auto r = co_await cancel_order(a.rest, bogus, q.ticker);
                        if (r.status == 429) {
                            ++refused;
                            code429 = classify(r.status, r.body).kind == Reply::RateLimited ? "RateLimited" : "not RateLimited";
                        }
                        ++done;
                    }
                },
                asio::detached);
        for (int k = 0; k < 250 && !refused && done < burst; ++k) co_await sleep_for(20ms);
        auto [cid, r] = co_await submit(a, q, spot->side, 1, true, "demo-tests: sent during the rate limit", "", cash);
        while (done < burst) co_await sleep_for(20ms);
        const Order* o = cid.empty() ? nullptr : a.ledger.orders().find(cid);
        if (!refused) run.skip(s8, "none of " + std::to_string(burst) + " cancels was refused: the burst was too slow");
        else if (!o) run.skip(s8, "the order was not sent (risk check)");
        else if (r.status != 429) {
            co_await cancel_ours(a, run, cid);
            run.skip(s8, std::to_string(refused) + " of " + std::to_string(burst) + " cancels refused for rate, but the order got through (HTTP " +
                             std::to_string(r.status) + "; canceled)");
        } else {
            co_await sleep_for(1s);
            const int n = co_await count_by_client_id(a.rest, q.ticker, cid);
            run.step(s8, code429 == "RateLimited" && o->state == State::Rejected && n == 0,
                     std::to_string(refused) + " of " + std::to_string(burst) + " cancels refused for rate; the order: HTTP 429, journaled as " +
                         state_name(o->state) + " (" + o->note + "), " + std::to_string(n) + " at Kalshi");
        }
    }

    // 9. After all that, the journal still agrees with Kalshi (orders, fills, positions, cash and groups) and the
    // account is ready to trade. A difference must show twice in a row, since a fill can reach one before the other.
    std::printf("\n9. Final check\n");
    {
        bool same = false;
        for (int k = 0; k < 3 && !(same && acc.ready()); ++k) {
            if (k) co_await sleep_for(2s);
            const int before = acc.checks();
            same = co_await acc.check() && acc.checks() > before;
        }
        auto left = co_await resting_at_kalshi(a.rest);
        std::string why;
        for (auto& p : acc.problems()) why += (why.empty() ? "" : "; ") + p;
        run.step("9. journal agrees with Kalshi at the end", same && acc.ready() && left.empty(),
                 std::string(same ? "the check found no differences" : "the check found differences") + (acc.ready() ? "; ready" : "; not ready") +
                     "; " + std::to_string(left.size()) + " order(s) resting at Kalshi" + (why.empty() ? "" : "; " + why));
    }

    std::printf("\nNot in this run: restart with open orders (feed-test step 6), cancel-on-pause (pause-test, at the demo's\n"
                "daily pause), and sequence gaps (book-test).\n");
    acc.stop();
    co_await wait_stopped(acc);
    co_return run.report();
}

// Cancel-on-pause (TRADING-MECHANISM Section 11). Every order the engine sends asks Kalshi to cancel it if trading
// pauses. The demo exchange pauses every day from 07:45 to 08:00 New York time (production only on Thursdays, 03:00
// to 05:00), so this waits for the next pause: start it within 3 hours before. From 3 minutes before the pause to 30
// seconds after it, about 20 minutes. Play money: 1c bids.
static asio::awaitable<int> pause_test(App& a) {
    Run run;
    auto sched = co_await a.rest.call(http::verb::get, "/exchange/schedule");
    if (!http_ok(sched) || sched.body.find("\"close_time\":\"07:45\"") == std::string::npos || sched.body.find("\"open_time\":\"08:00\"") == std::string::npos) {
        std::printf("The demo's schedule no longer shows the daily 07:45 to 08:00 pause:\n%s\n", sched.body.substr(0, 800).c_str());
        co_return 1;
    }
    auto now_s = [] { return wall_ns() / 1'000'000'000; };
    auto utc = [](int64_t t) {
        time_t tt = t;
        tm g{};
        gmtime_r(&tt, &g);
        char b[32];
        std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &g);
        return std::string(b);
    };
    int64_t start = 0;
    for (int d = -1; d <= 2 && !start; ++d) {
        time_t t = now_s() + d * 86400;
        tm g{};
        gmtime_r(&t, &g);
        char date[16];
        std::strftime(date, sizeof date, "%Y-%m-%d", &g);
        const int64_t s = ny_to_utc(date, "07:45");
        if (s - now_s() > 120) start = s;   // the first pause still more than 2 minutes away
    }
    const int64_t end = start + 15 * 60;
    std::printf("The demo pauses trading at %s UTC (07:45 New York time) until %s UTC.\n", utc(start).c_str(), utc(end).c_str());
    if (start - now_s() > 3 * 3600) {
        std::printf("That is %.1f hours away. Start this within 3 hours of it.\n", (start - now_s()) / 3600.0);
        co_return 1;
    }
    std::printf("Waiting until 3 minutes before it (keep the computer awake).\n");
    while (now_s() < start - 180) co_await sleep_for(5s);
    if (now_s() > start - 100) {
        std::printf("Too late to set up before the pause (did the computer sleep?). Try again tomorrow.\n");
        co_return 1;
    }
    auto picks = co_await pick(a);
    const auto spot = picks ? safe_spot(*picks) : std::nullopt;
    if (!spot) {
        std::printf("No strike with a YES bid of 2c or more to place a 1c bid by; try again tomorrow.\n");
        co_return 1;
    }
    const Quote q = spot->q;

    std::printf("\n1. Start\n");
    Account acc(a.io, a.tls, a.rest, a.signer, a.ledger, kxbtcd_shard);
    acc.log = run.logger("[account]");
    const bool ready = co_await acc.start(true);
    run.step("1. start", ready, ready ? "ready" : "not ready");
    if (!ready) {
        acc.stop();
        co_await wait_stopped(acc);
        co_return run.report();
    }

    // 2 and 3. A 1c bid resting into the pause: Kalshi should cancel it as the pause begins.
    std::printf("\n2. Rest a 1c %s bid on %s into the pause\n", spot->side_name(), q.ticker.c_str());
    size_t from = run.seen.size();
    auto [cid, r] = co_await submit(a, q, spot->side, 1, true, "pause-test: resting into the pause");
    auto resting = cid.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid + " resting");
    run.step("2. order resting before the pause", resting.has_value(), resting ? "resting " + seconds(start - now_s()) + " before the pause" : "not resting");
    if (resting) {
        std::printf("\n3. Wait for the pause\n");
        const int64_t wait_ms = std::max<int64_t>(0, (start + 120) * 1000 - wall_ns() / 1'000'000);
        auto gone = co_await run.wait_end(from, cid, std::chrono::milliseconds(wait_ms));
        const double after = gone ? (gone->ns - start * 1'000'000'000) / 1e9 : 0;
        const Order* o = a.ledger.orders().find(cid);
        run.step("3. resting order canceled at the pause", gone && o->state == State::Canceled && after > -5 && after < 60,
                 gone ? "Kalshi reported it " + std::string(state_name(o->state)) + " " + seconds(after) + " after the pause began"
                      : "still there 2 minutes into the pause");
        if (!gone) co_await cancel_ours(a, run, cid);
    } else run.skip("3. resting order canceled at the pause", "nothing resting");

    // 4. A new order during the pause is refused, and recorded as refused.
    while (now_s() < start + 60) co_await sleep_for(1s);
    std::printf("\n4. Try a 1c bid during the pause\n");
    auto st = co_await a.rest.call(http::verb::get, "/exchange/status");
    const bool paused_status = http_ok(st) && st.body.find("\"trading_active\":false") != std::string::npos;
    auto [cid2, r2] = co_await submit(a, q, spot->side, 1, true, "pause-test: during the pause");
    Reply rep = classify(r2.status, r2.body);
    const Order* o2 = cid2.empty() ? nullptr : a.ledger.orders().find(cid2);
    if (!o2) run.skip("4. orders refused during the pause", "not sent (risk check)");
    else {
        run.step("4. orders refused during the pause", rep.kind == Reply::Paused && o2->state == State::Rejected,
                 "HTTP " + std::to_string(r2.status) + " " + rep.code + ", journaled " + state_name(o2->state) +
                     (paused_status ? "; the exchange status says trading is paused" : "; the exchange status does not say paused"));
        if (o2->state != State::Rejected) co_await cancel_ours(a, run, cid2);
    }

    // 5. Trading resumes: a new order rests again.
    while (now_s() < end + 30) co_await sleep_for(1s);
    std::printf("\n5. After the pause\n");
    int drops = 0;
    for (auto& s : run.seen)
        if (s.ns > start * 1'000'000'000 && s.ns < end * 1'000'000'000 && s.line.starts_with("disconnected")) ++drops;
    auto st2 = co_await a.rest.call(http::verb::get, "/exchange/status");
    const bool active = http_ok(st2) && st2.body.find("\"trading_active\":true") != std::string::npos;
    auto after = co_await pick(a, true);
    std::optional<Spot> m = after ? safe_spot(*after) : std::nullopt;
    if (!m && after && after->cheapest_ask && after->cheapest_ask->yes_ask_e4 >= 300) m = Spot{*after->cheapest_ask, Buy::Yes};   // must not cross
    if (!m) run.skip("5. trading resumes after the pause", "nowhere to rest a 1c bid yet");
    else {
        from = run.seen.size();
        auto [cid3, r3] = co_await submit(a, m->q, m->side, 1, true, "pause-test: after the pause");
        auto rest3 = cid3.empty() ? std::nullopt : co_await run.wait_for(from, "order " + cid3 + " resting");
        run.step("5. trading resumes after the pause", active && rest3,
                 std::string(active ? "the exchange status says trading" : "the exchange status does not say trading") +
                     (rest3 ? "; a new order rests" : "; a new order did not rest") + "; the WebSocket dropped " + std::to_string(drops) +
                     " times during the pause" + (acc.ready() ? "; ready" : "; not ready"));
        co_await cancel_ours(a, run, cid3);
    }
    acc.stop();
    co_await wait_stopped(acc);
    co_return run.report();
}

// The engine's own book feed (market_feed.hpp), end to end on the demo exchange. Play money: 1c bids that rest on a
// strike far from the money and are canceled.
static asio::awaitable<int> book_test(App& a) {
    Run run;
    auto picks = co_await pick(a);
    if (!picks) co_return 1;
    const auto spot = safe_spot(*picks);
    if (!spot) {
        std::printf("The demo book is too thin right now (no strike with a YES bid of 2c or more); try again in a few minutes.\n");
        co_return 1;
    }
    const Quote q = spot->q;
    const bool yes = spot->side == Buy::Yes;
    std::printf("  Orders that should rest: 1c %s bids on %s.\n", spot->side_name(), q.ticker.c_str());

    Account acc(a.io, a.tls, a.rest, a.signer, a.ledger, kxbtcd_shard);
    acc.log = run.logger("[account]");
    MarketFeed feed(a.io, a.tls, a.rest, a.signer, std::chrono::hours(3));
    feed.log = run.logger("[feed]");
    bool everything = false;   // step 1 follows about half the markets, step 2 the rest
    feed.want = [&](const MarketInfo& m) { return everything || std::hash<std::string>{}(m.ticker) % 2 == 0; };
    auto finish = [&]() -> asio::awaitable<int> {
        feed.stop();
        acc.stop();
        for (int k = 0; k < 200 && !feed.stopped(); ++k) co_await sleep_for(50ms);
        co_await wait_stopped(acc);
        co_return run.report();
    };
    auto rest_one = [&](const char* why) -> asio::awaitable<std::string> {
        auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
        Intent i = intent_for(q, spot->side, 1, true, 5, why);
        Verdict v = cash ? demo_check(a, i, a.ledger.orders(), 0, *cash) : Verdict{false, "cash unreadable"};
        if (!v.ok) {
            std::printf("   risk check refused: %s\n", v.why.c_str());
            co_return "";
        }
        co_await send_order(a, i);
        co_return i.client_id;
    };
    // The size at 1c on our side of the book, as the feed has it; -1 while the book isn't trusted.
    auto ours = [&] { return feed.state().books().level(q.ticker, yes, 100).value_or(-1); };
    auto wait_until = [&](std::function<bool()> ok, std::chrono::milliseconds w) -> asio::awaitable<bool> {
        const int64_t deadline = wall_ns() + std::chrono::duration_cast<std::chrono::nanoseconds>(w).count();
        while (!ok() && wall_ns() < deadline) co_await sleep_for(5ms);
        co_return ok();
    };
    auto counts = [&] {
        return std::to_string(feed.state().trusted()) + " of " + std::to_string(feed.state().wanted().size()) + " books trusted";
    };

    // 1. The account (to place and cancel the test's orders), then the feed with about half the markets.
    std::printf("\n1. Start: the account, then the feed with about half the markets\n");
    const bool ready = co_await acc.start(true);
    if (!ready) {
        run.step("1. start", false, "the account is not ready");
        for (auto& p : acc.problems()) std::printf("   problem: %s\n", p.c_str());
        co_return co_await finish();
    }
    const int64_t t1 = wall_ns();
    const bool first = co_await feed.start(15s);
    run.step("1. start", first, counts() + " after " + ms(wall_ns() - t1) + (feed.state().wanted().empty() ? " (no markets listed)" : ""));
    if (!first) co_return co_await finish();

    // 2. The rest of the markets join the subscription: their snapshots arrive, and the acknowledgment's sequence
    // number isn't taken for lost messages.
    std::printf("\n2. The other markets added\n");
    {
        const size_t before = feed.state().wanted().size();
        everything = true;
        const int64_t t = wall_ns();
        const bool listed = co_await feed.refresh_markets();
        const bool all = listed && co_await feed.wait_trusted(10s);
        const size_t added = feed.state().wanted().size() - before;
        run.step("2. markets added", all && added > 0 && feed.state().gaps() == 0,
                 std::to_string(added) + " added; " + counts() + " after " + ms(wall_ns() - t) + "; " + std::to_string(feed.state().gaps()) +
                     " gaps");
    }

    // 3. The settlement index Kalshi relays (the engine's center), if the demo exchange relays it.
    std::printf("\n3. The relayed index\n");
    {
        const int64_t t = wall_ns();
        co_await wait_until([&] { return feed.state().last_index_ns() > 0; }, 5s);
        auto c = feed.state().market().center(wall_ns(), 5'000'000'000);
        if (!c) run.skip("3. relayed index", "no index value from the demo exchange in " + ms(wall_ns() - t));
        else {
            char b[64];
            std::snprintf(b, sizeof b, "center $%.2f, %s old", *c, ms(wall_ns() - feed.state().last_index_ns()).c_str());
            run.step("3. relayed index", true, b);
        }
    }

    // 4. Books against Kalshi's REST copies: up to 25, those with orders first.
    std::printf("\n4. Books against Kalshi's REST copies\n");
    {
        std::vector<std::string> busy, empty;
        for (auto& t : feed.state().wanted()) {
            auto d = feed.state().books().depth(t);
            (d && (d->yes.size() + d->no.size()) ? busy : empty).push_back(t);
        }
        busy.insert(busy.end(), empty.begin(), empty.end());
        if (busy.size() > 25) busy.resize(25);
        int matched = 0, levels = 0;
        std::string misses;
        for (auto& t : busy) {
            auto c = co_await feed.check_book(t);
            matched += c.matched;
            if (auto d = feed.state().books().depth(t)) levels += int(d->yes.size() + d->no.size());
            if (!c.matched) misses += (misses.empty() ? "" : "; ") + t + ": " + c.detail;
            co_await sleep_for(100ms);
        }
        run.step("4. books match REST", !busy.empty() && matched == int(busy.size()),
                 std::to_string(matched) + " of " + std::to_string(busy.size()) + " matched (" + std::to_string(levels) + " price levels)" +
                     (misses.empty() ? "" : "; " + misses));
    }

    // 5. Our own 1c bid shows on the feed's book, and its cancel takes it off.
    std::printf("\n5. A 1c %s bid on %s, seen on the feed\n", spot->side_name(), q.ticker.c_str());
    {
        const char* s5 = "5. our order on the feed";
        const int64_t before = ours();
        const int64_t sent = wall_ns();
        const std::string cid = before < 0 ? "" : co_await rest_one("book-test: seen on the feed");
        const Order* o = cid.empty() ? nullptr : a.ledger.orders().find(cid);
        if (before < 0) run.step(s5, false, "the book is not trusted");
        else if (!o) run.skip(s5, "the order was not sent");
        else {
            const bool shown = co_await wait_until([&] { return ours() >= before + 100; }, 5s);
            const int64_t shown_ns = wall_ns() - sent;
            const int64_t with = ours();
            const int64_t cancel_sent = wall_ns();
            co_await cancel_ours(a, run, cid);
            const bool gone = shown && co_await wait_until([&] { return ours() >= 0 && ours() <= with - 100; }, 5s);
            if (o->filled_e2 > 0) run.skip(s5, "the order filled (a demo bot sold into it)");
            else
                run.step(s5, shown && gone,
                         std::string(shown ? "on the book " + ms(shown_ns) + " after sending" : "not on the book within 5 s") +
                             (gone ? ", off it " + ms(wall_ns() - cancel_sent) + " after the cancel" : shown ? ", but still there after the cancel" : ""));
        }
    }

    // 6. A lost message: one book message is dropped on purpose, and our order's next change shows the jump. Every
    // book is untrusted, fresh snapshots are asked for, and the books are whole again.
    std::printf("\n6. A lost message\n");
    {
        const char* s6 = "6. lost message repaired";
        const uint64_t gaps = feed.state().gaps(), requests = feed.state().snapshot_requests();
        feed.lose_next_book_message();
        const std::string cid = co_await rest_one("book-test: a lost message");
        bool seen = co_await wait_until([&] { return feed.state().gaps() > gaps; }, 2s);
        if (!cid.empty()) co_await cancel_ours(a, run, cid);
        if (!seen) seen = co_await wait_until([&] { return feed.state().gaps() > gaps; }, 5s);
        const int64_t t = wall_ns();
        const bool whole = seen && co_await feed.wait_trusted(10s);
        auto check = whole ? co_await feed.check_book(q.ticker) : MarketFeed::BookCheck{};
        if (cid.empty()) run.skip(s6, "the order was not sent");
        else
            run.step(s6, seen && whole && check.matched && feed.state().snapshot_requests() > requests,
                     std::string(seen ? "gap seen" : "no gap seen") + "; " + std::to_string(feed.state().snapshot_requests() - requests) +
                         " snapshot request(s); " + (whole ? "all trusted again after " + ms(wall_ns() - t) : counts()) +
                         (whole ? std::string("; ") + q.ticker + (check.matched ? " matches REST" : " differs from REST: " + check.detail) : ""));
    }

    // 7. A dropped connection: the feed reconnects, subscribes again and every book is whole.
    std::printf("\n7. A dropped connection\n");
    {
        const int conns = feed.socket().connections();
        const int64_t t = wall_ns();
        feed.drop_connection("book-test");
        const bool back = co_await wait_until([&] { return feed.socket().connections() > conns && feed.state().all_trusted(); }, 20s);
        run.step("7. reconnect", back, back ? "all " + std::to_string(feed.state().trusted()) + " books trusted again after " + ms(wall_ns() - t)
                                            : counts() + " after 20 s");
    }

    // 8. At the end: a few books against REST again, no errors from Kalshi, the one gap of step 6, and the account
    // still agrees with Kalshi with nothing left resting.
    std::printf("\n8. Final check\n");
    {
        int matched = 0, tried = 0;
        for (auto& t : feed.state().wanted()) {
            if (tried == 5) break;
            auto d = feed.state().books().depth(t);
            if (!d || d->yes.size() + d->no.size() == 0) continue;
            ++tried;
            matched += (co_await feed.check_book(t)).matched;
            co_await sleep_for(100ms);
        }
        bool same = false;
        for (int k = 0; k < 3 && !(same && acc.ready()); ++k) {
            if (k) co_await sleep_for(2s);
            const int before = acc.checks();
            same = co_await acc.check() && acc.checks() > before;
        }
        auto left = co_await resting_at_kalshi(a.rest);
        const auto& s = feed.state();
        run.step("8. final check", matched == tried && s.errors() == 0 && s.gaps() == 1 && same && acc.ready() && left.empty(),
                 std::to_string(matched) + " of " + std::to_string(tried) + " books match REST; " + std::to_string(s.errors()) + " errors, " +
                     std::to_string(s.gaps()) + " gap(s), " + std::to_string(s.index_gaps()) + " index gap(s), " +
                     std::to_string(s.snapshot_requests()) + " snapshot requests, " + std::to_string(s.messages()) + " messages; account " +
                     (same && acc.ready() ? "agrees" : "differs") + "; " + std::to_string(left.size()) + " order(s) resting at Kalshi");
    }
    co_return co_await finish();
}

// An order's expiry as Kalshi reports it (GET /portfolio/orders/{id}): every field whose name begins with
// "expiration", as text, and the expiry in UTC seconds if one of them reads as a time (0 if none does).
static std::pair<std::string, int64_t> order_expiry(const std::string& body) {
    simdjson::dom::parser p;
    simdjson::dom::element doc, order;
    simdjson::dom::object fields;
    if (p.parse(body).get(doc) || doc["order"].get(order) || order.get_object().get(fields)) return {"unreadable", 0};
    std::string text;
    int64_t at = 0;
    for (auto f : fields) {
        if (!f.key.starts_with("expiration")) continue;
        text += (text.empty() ? "" : " ") + std::string(f.key) + "=" + simdjson::minify(f.value);
        int64_t n = 0;
        std::string_view v;
        if (!f.value.get_int64().get(n) && n > 0) at = n > 100'000'000'000 ? n / 1000 : n;
        else if (!f.value.get_string().get(v)) {
            if (const int64_t t = rfc3339_ms(std::string(v))) at = t / 1000;
        }
    }
    return {text.empty() ? "no expiration field" : text, at};
}

// E9-M's expiry renewal (quote_loop.hpp), end to end on the demo exchange. Play money: a 1c bid on a strike far from
// the money, which doesn't fill, then canceled. About 80 seconds.
// The loss stops' inputs (stops.hpp) against Kalshi's own records, sending no orders. For the account's latest settled
// markets: the result GET /markets gives (what QuoteLoop reads) must be the settlement's, Kalshi's revenue must be $1 a
// contract on the side that won (what event_result assumes), and event_result, given the contracts at their average
// price, must make what Kalshi's settlement made.
static asio::awaitable<int> result_test(App& a) {
    Run run;
    const HttpReply r = co_await a.rest.call(http::verb::get, "/portfolio/settlements?limit=50");
    const std::vector<Settlement> list = http_ok(r) ? parse_settlements(r.body, nullptr) : std::vector<Settlement>{};
    run.step("1. settlements read", http_ok(r) && !list.empty(),
             http_ok(r) ? std::to_string(list.size()) + " settled markets on the account" : "HTTP " + std::to_string(r.status));
    if (list.empty()) co_return run.report();
    std::printf("\n%-34s %-7s %-7s %9s %9s %9s %9s  %s\n", "market", "result", "GET", "contracts", "cost", "revenue", "made", "event_result");
    int checked = 0, results_ok = 0, revenue_ok = 0, formula_ok = 0, formula_n = 0;
    for (const Settlement& s : list) {
        if (checked >= 15) break;
        if (s.yes_e2 == 0 && s.no_e2 == 0) continue;
        ++checked;
        const std::optional<MarketResult> m = co_await market_result(a.rest, s.ticker);
        const std::optional<bool> w = m ? yes_won(*m) : std::nullopt;
        const bool same = w && std::string(*w ? "yes" : "no") == s.result;
        results_ok += same;
        const int64_t payout_e6 = w ? (*w ? s.yes_e2 : s.no_e2) * 10'000 : -1;
        revenue_ok += payout_e6 == s.revenue_e6;
        // event_result on the same contracts, one side held at its average price, when that is a whole e4 price
        std::string er = "-";
        const bool yes_side = s.yes_e2 > 0;
        const int64_t n = yes_side ? s.yes_e2 : s.no_e2, cost = yes_side ? s.yes_cost_e6 : s.no_cost_e6;
        if (w && (s.yes_e2 == 0 || s.no_e2 == 0) && cost % n == 0 && s.fee_e6 % 100 == 0) {
            Orders o;
            Intent i;
            i.client_id = "check";
            i.ticker = s.ticker;
            i.event = s.event;
            i.side = yes_side ? Buy::Yes : Buy::No;
            i.price_e4 = cost / n;
            i.count_e2 = n;
            i.rest = true;
            o.add(i, 1);
            o.sent("check", 2);
            o.created("check", "oid", n, 0, 3);
            o.fill("t", "oid", "check", n, s.fee_e6 / 100, 4);
            const std::optional<EventResult> e = event_result(o, s.event, {{s.ticker, *w}});
            ++formula_n;
            const bool ok = e && e->pnl_e6 == settlement_pnl_e6(s);
            formula_ok += ok;
            er = e ? signed_dollars(e->pnl_e6) + (ok ? " same" : " DIFFERENT") : "none";
        }
        std::printf("%-34s %-7s %-7s %9s %9s %9s %9s  %s\n", s.ticker.c_str(), s.result.c_str(),
                    m ? (m->status + ":" + m->result).substr(0, 7).c_str() : "unread", money::count_str(n).c_str(),
                    money::format(cost / 10'000, 2).c_str(), money::format(s.revenue_e6 / 10'000, 2).c_str(),
                    signed_dollars(settlement_pnl_e6(s)).c_str(), er.c_str());
    }
    std::printf("\n");
    run.step("2. GET /markets gives the settled result", checked > 0 && results_ok == checked,
             std::to_string(results_ok) + " of " + std::to_string(checked) + " markets agree");
    run.step("3. revenue is $1 a contract that won", checked > 0 && revenue_ok == checked,
             std::to_string(revenue_ok) + " of " + std::to_string(checked) + " settlements");
    run.step("4. event_result makes what Kalshi's settlement made", formula_n > 0 && formula_ok == formula_n,
             std::to_string(formula_ok) + " of " + std::to_string(formula_n) + " settlements with one side at a whole price");
    const auto one = co_await settlements_for(a.rest, list.front().ticker);
    run.step("5. settlements for one market", one && !one->empty() && std::all_of(one->begin(), one->end(), [&](const Settlement& s) {
                 return s.ticker == list.front().ticker; }),
             one ? std::to_string(one->size()) + " for " + list.front().ticker : "unreadable");
    co_return run.report();
}

// The cash check (reconcile.hpp) on the whole history of shard 2, sending no orders: starting from $0 before anything
// reached the shard, Kalshi's own transfers, fills and settlements must add up to the cash on it now. Then the same
// from a reading in the middle of that history, made up from the records before it.
static asio::awaitable<int> cash_test(App& a) {
    Run run;
    const auto resting = co_await resting_at_kalshi(a.rest);
    if (!resting.empty()) {
        std::printf("%zu orders rest on the account: their cash may be held back, so the check would be off. Try when nothing rests.\n",
                    resting.size());
        co_return 1;
    }
    const std::optional<int64_t> cash = co_await shard_cash_e6(a.rest, kxbtcd_shard);
    const int64_t now = wall_ns() / 1'000'000;
    run.step("1. cash read", cash.has_value(), cash ? dollars4(*cash) + " on shard 2" : "unreadable");
    if (!cash) co_return run.report();
    const auto fills = co_await fills_since(a.rest, 0);
    const auto settled = co_await settlements_since(a.rest, 0);
    const auto moved = co_await transfers_since(a.rest, 0);
    run.step("2. records read", true, std::to_string(fills.size()) + " fills, " + std::to_string(settled.size()) + " settlements, " +
                                          std::to_string(moved.size()) + " transfers on the account");
    for (const auto& t : moved)
        std::printf("   transfer %s: %s shard %lld -> shard %lld, %s\n", t.status.c_str(), dollars4(t.amount_e6).c_str(), (long long)t.from_shard,
                    (long long)t.to_shard, t.id.substr(0, 8).c_str());
    const CashCheck all = reconcile_cash(CashBase{0, 0}, now, *cash, kxbtcd_shard, fills, settled, moved, {});
    run.step("3. the whole history explains the cash", all.ok(), cash_summary(all, CashBase{0, 0}, kxbtcd_shard) +
                                                                    (all.ok() ? "" : "; " + all.problems.front()));
    // A reading made up at the middle fill: its cash is what the records before it add up to.
    std::vector<int64_t> times;
    for (const auto& f : fills)
        if (f.exchange_index == kxbtcd_shard) times.push_back(f.ts_ms);
    std::sort(times.begin(), times.end());
    if (times.size() >= 2) {
        const int64_t mid = times[times.size() / 2] - 1;
        const CashCheck before = reconcile_cash(CashBase{0, 0}, mid, 0, kxbtcd_shard, fills, settled, moved, {});
        const CashBase b{mid, before.expected_e6};
        const CashCheck after = reconcile_cash(b, now, *cash, kxbtcd_shard, fills, settled, moved, {});
        run.step("4. from a reading in the middle", after.ok() && before.fills + after.fills == all.fills,
                 cash_summary(after, b, kxbtcd_shard));
        const CashCheck off = reconcile_cash(b, now, *cash + 10'000, kxbtcd_shard, fills, settled, moved, {});
        run.step("5. a cent too much is caught", !off.ok(), off.ok() ? "not caught" : off.problems.front());
    }
    co_return run.report();
}

static asio::awaitable<int> amend_test(App& a) {
    Run run;
    auto picks = co_await pick(a);
    if (!picks) co_return 1;
    const auto spot = safe_spot(*picks);
    if (!spot) {
        std::printf("No strike where a 1c bid would rest without filling; try again later.\n");
        co_return 1;
    }
    std::printf("\n1. Rest a 1c %s bid on %s that expires in 60 seconds\n", spot->side_name(), spot->q.ticker.c_str());
    const auto cash = co_await shard_cash(a.rest, kxbtcd_shard);
    const Intent i = intent_for(spot->q, spot->side, 1, true, 1, "amend-test");
    const Verdict v = cash ? demo_check(a, i, a.ledger.orders(), 0, *cash) : Verdict{false, "cash unreadable"};
    if (!v.ok) {
        std::printf("   risk check refused: %s\n", v.why.c_str());
        co_return 1;
    }
    co_await send_order(a, i);
    const std::string cid = i.client_id;
    const Order* o = a.ledger.orders().find(cid);
    run.step("1. order resting", o && o->state == State::Resting, o ? state_name(o->state) : "not placed");
    if (!o || o->state != State::Resting) co_return run.report();
    const std::string oid = o->order_id;
    const int64_t first = o->intent.expire_s;
    // Kalshi's read host can lag its trading host by a moment (seen December 30: an order not found just after it was
    // placed, and the old expiry shown just after an amend), so each read waits up to 5 seconds for what it expects.
    auto look_for = [&](int64_t expiry) -> asio::awaitable<std::tuple<std::string, int64_t, int64_t, std::optional<OrderUpdate>>> {
        const int64_t t0 = wall_ns();
        std::pair<std::string, int64_t> e{"no reply", 0};
        std::optional<OrderUpdate> u;
        for (int k = 0; k < 25; ++k) {
            if (k) co_await sleep_for(200ms);
            const HttpReply r = co_await a.rest.call(http::verb::get, "/portfolio/orders/" + oid);
            if (!http_ok(r)) continue;
            e = order_expiry(r.body);
            u = parse_order(r.body);
            if (e.second == expiry) break;
        }
        co_return std::tuple{e.first, e.second, (wall_ns() - t0) / 1'000'000, u};
    };
    auto [before, before_s, before_ms, before_u] = co_await look_for(first);
    run.step("2. Kalshi reports the expiry", before_s == first,
             before + " (sent " + std::to_string(first) + "), read after " + std::to_string(before_ms) + " ms");

    std::printf("\n3. Push the expiry out by 2 minutes with an amend\n");
    const int64_t later = first + 120;
    const HttpReply am = co_await amend_expiry(a.rest, *a.ledger.orders().find(cid), later);
    const auto parsed = http_ok(am) ? parse_amended(am.body) : std::nullopt;
    run.step("3. amend accepted, same order ID", parsed && parsed->order_id == oid,
             "HTTP " + std::to_string(am.status) + " in " + ms_taken(am) + ": " + am.body.substr(0, 300));
    auto [after, after_s, after_ms, u] = co_await look_for(later);
    run.step("4. new expiry, still resting, nothing else changed", after_s == later && u && u->status == "resting" && u->remaining_e2 == 100,
             after + (u ? ", " + u->status + ", remaining " + money::count_str(u->remaining_e2) : ", unreadable") + ", read after " +
                 std::to_string(after_ms) + " ms");
    const HttpReply again = co_await amend_expiry(a.rest, *a.ledger.orders().find(cid), later);
    run.step("5. the same amend again changes nothing", again.status == 400 && reply_code(again.body) == "AMEND_ORDER_NO_OP",
             "HTTP " + std::to_string(again.status) + " " + again.body.substr(0, 200));

    const int64_t wait_s = first + 8 - wall_ns() / 1'000'000'000;
    std::printf("\n6. Wait %lld s, past the first expiry\n", (long long)std::max<int64_t>(0, wait_s));
    if (wait_s > 0) co_await sleep_for(std::chrono::seconds(wait_s));
    co_await refresh(a, cid);
    o = a.ledger.orders().find(cid);
    run.step("6. still resting after its first expiry", o && o->state == State::Resting, o ? state_name(o->state) : "gone");

    std::printf("\n7. Cancel it\n");
    co_await cancel(a, cid);
    for (int k = 0; k < 5 && (o = a.ledger.orders().find(cid)) && !terminal(o->state); ++k) {
        co_await sleep_for(1s);
        co_await refresh(a, cid);
    }
    o = a.ledger.orders().find(cid);
    run.step("7. canceled", o && (o->state == State::Canceled || o->state == State::Filled), o ? state_name(o->state) : "gone");
    co_return run.report();
}

static asio::awaitable<int> run(App& a, std::vector<std::string> v) {
    std::string c = v[0];
    std::vector<std::string> args(v.begin() + 1, v.end());
    if (c == "balance" && args.empty()) co_return co_await balance(a.rest);
    if (c == "fund-shard" && args.size() == 1) co_return co_await fund_shard(a.rest, args[0]);
    if (c == "markets" && args.empty()) co_return co_await markets(a.rest);
    if (c == "rest" || c == "take") co_return co_await place(a, args, c == "rest");
    if (c == "cancel" && args.size() == 1) co_return co_await cancel(a, args[0]);
    if (c == "cancel-all" && args.empty()) co_return co_await kill_switch(a);
    if (c == "sync" && args.empty()) { co_await sync_all(a); print_status(a); co_return 0; }
    if (c == "status" && args.empty()) { print_status(a); co_return 0; }
    if (c == "orders" && args.empty()) co_return co_await orders(a);
    if (c == "get" && args.size() == 1 && args[0].starts_with("/")) co_return co_await get(a.rest, args[0]);
    if (c == "feed-test" && args.empty()) co_return co_await feed_test(a);
    if (c == "group-test" && args.empty()) co_return co_await group_test(a);
    if (c == "demo-tests" && args.empty()) co_return co_await demo_tests(a);
    if (c == "pause-test" && args.empty()) co_return co_await pause_test(a);
    if (c == "book-test" && args.empty()) co_return co_await book_test(a);
    if (c == "amend-test" && args.empty()) co_return co_await amend_test(a);
    if (c == "result-test" && args.empty()) co_return co_await result_test(a);
    if (c == "cash-test" && args.empty()) co_return co_await cash_test(a);
    std::fputs(usage, stderr);
    co_return 2;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);   // each line as it happens, even into a pipe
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
        App a{rest, ledger, RiskGate{}, io, tls, &signer, journal};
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
