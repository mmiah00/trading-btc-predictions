// Tests for E9-M's order decisions (quoter.hpp) on hand-made snapshots and journals, and the amend and exchange-status
// messages: build/quoter_tests
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "quoter.hpp"
#include "stops.hpp"
#include <unistd.h>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <vector>

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define EQ(a, b) do { ++checks; auto va = (a); auto vb = (b); if (!(va == vb)) { ++failures; \
    std::printf("  FAILED %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)
static void test(const char* name, const std::function<void()>& f) {
    int before = failures;
    f();
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

constexpr int64_t kSettles = 1798405200000;   // 2026-12-27 21:00 UTC, 4 p.m. in New York, a Sunday
constexpr int64_t kNow = kSettles - 1'800'000;   // 30 minutes before
const std::string kEvent = "KXBTCD-26DEC2716";
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr int64_t kMs = 1'000'000;   // nanoseconds per millisecond

// One event's strikes with p1 and books set by hand, as in test_shadow.cpp: mean 48,500, width $150, BTC volatility $3
// a square-root second, so the margin is its 1 cent floor away from the money.
struct World {
    std::vector<MarketInfo> markets;
    std::vector<double> p1;
    std::vector<std::optional<BookQuote>> books;
    Distribution dist;
    std::string status = "ok";
    int64_t book_age_ms = 0;

    explicit World(std::vector<double> strikes) {
        for (double k : strikes) {
            MarketInfo m;
            char t[64];
            std::snprintf(t, sizeof t, "%s-T%.2f", kEvent.c_str(), k);
            m.ticker = t;
            m.event = kEvent;
            m.strike = k;
            m.close_ms = kSettles;
            m.open_ms = kSettles - 3'600'000;
            markets.push_back(m);
            p1.push_back(0.5);
            books.push_back(BookQuote{});
        }
        dist.settles_ms = kSettles;
        dist.mean = 48500;
        dist.sd = dist.width = 150;
        dist.nu = kInf;
        dist.var_per_s = std::pow(3.0 / 48500, 2);
    }
    size_t at_strike(double k) const {
        for (size_t i = 0; i < markets.size(); ++i)
            if (markets[i].strike == k) return i;
        return size_t(-1);
    }
    void ask(double k, int64_t ask_e4, int64_t size_e2 = 10000) { books[at_strike(k)] = BookQuote{ask_e4 - 100, ask_e4, 100, size_e2}; }
    void bid(double k, int64_t bid_e4, int64_t size_e2 = 10000) { books[at_strike(k)] = BookQuote{bid_e4, bid_e4 + 100, size_e2, 100}; }
    void p(double k, double v) { p1[at_strike(k)] = v; }
    const std::string& ticker(double k) const { return markets[at_strike(k)].ticker; }

    Snapshot at(int64_t t) const {
        Snapshot s;
        s.at_ms = t;
        s.settles_ms = kSettles;
        s.event = kEvent;
        s.status = status;
        s.center = 48500;
        s.center_age_ms = 0;
        s.book_age_ms = book_age_ms;
        s.dist = dist;
        s.dist->tau_s = double(kSettles - t) / 1000;
        for (size_t i = 0; i < markets.size(); ++i) s.strikes.push_back({&markets[i], p1[i], books[i]});
        return s;
    }
};

// A world with one strike worth quoting: 48,800 with p1 4% and a 7 cent ask (edge 3 cents over a 1 cent margin).
static World quotable() {
    World w({48700, 48800, 48900});
    w.p(48700, 0.10), w.ask(48700, 1000);   // edge 0
    w.p(48800, 0.04), w.ask(48800, 700);
    w.p(48900, 0.02), w.ask(48900, 200);    // under 3 cents
    return w;
}

static const QuoteGate kOpen{true, true, true, "", 100};   // $1 on one event: $25 x 4%
static Schedule schedule(std::vector<int64_t> releases = {}) {
    releases.push_back(kSettles / 1000 + 365 * 86400);   // the calendar runs a year past the test
    return Schedule(releases);
}

// Places what the quoter decided and has Kalshi accept it, resting.
static std::string rest_it(Orders& orders, const QuoteAction& a, int64_t ns, const std::string& oid = "oid-1") {
    orders.add(a.intent, ns);
    orders.sent(a.intent.client_id, ns);
    orders.created(a.intent.client_id, oid, 0, a.intent.count_e2, ns);
    return a.intent.client_id;
}

static void decision_tests() {
    test("places one YES ask, as a NO bid, on the best strike, expiring in 60 s", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const QuoteAction a = q.decide(w.at(kNow), orders, kOpen, kNow);
        EQ(a.kind, QuoteAction::Place);
        EQ(a.intent.ticker, w.ticker(48800));
        EQ(a.intent.event, kEvent);
        CHECK(a.intent.side == Buy::No);
        EQ(a.intent.price_e4, int64_t(9300));
        EQ(yes_price_e4(a.intent), int64_t(700));
        EQ(a.intent.count_e2, int64_t(100));
        CHECK(a.intent.rest);
        EQ(a.intent.expire_s, kNow / 1000 + 60);
        CHECK(a.intent.client_id.rfind("e9m-", 0) == 0);
        CHECK(a.candidate && a.candidate->yes_e4 == 700 && a.candidate->side == Buy::No);
        // The order body Kalshi gets: a post-only YES ask at 7 cents, canceled if trading pauses.
        const std::string body = create_order_body(a.intent, "g1");
        CHECK(body.find("\"side\":\"ask\"") != std::string::npos);
        CHECK(body.find("\"price\":\"0.0700\"") != std::string::npos);
        CHECK(body.find("\"post_only\":true") != std::string::npos);
        CHECK(body.find("\"cancel_order_on_pause\":true") != std::string::npos);
        CHECK(body.find("\"expiration_time\":" + std::to_string(kNow / 1000 + 60)) != std::string::npos);
    });

    test("sizes from the basis: as many contracts as the event's share buys, none when it buys none", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        QuoteGate g = kOpen;
        g.event_budget_cents = 400;   // $100 x 4%: NO at 93 cents with its fee, four fit in $4
        EQ(q.decide(w.at(kNow), orders, g, kNow).intent.count_e2, int64_t(400));
        EQ(contracts_within(400, 9300, 100), int64_t(4));
        EQ(contracts_within(100, 9300, 100), int64_t(1));
        EQ(contracts_within(93, 9300, 100), int64_t(0));     // 93 cents plus a cent of fee is over 93
        EQ(contracts_within(100'000, 9300, 100), int64_t(100));   // the guard
        g.event_budget_cents = 90;
        EQ(q.decide(w.at(kNow), orders, g, kNow).why, std::string("the event's share of the balance is too small for one contract"));
        g.event_budget_cents = 0;
        EQ(q.decide(w.at(kNow), orders, g, kNow).why, std::string("the balance orders are sized from is unknown"));
    });

    test("what is left of a partly filled order keeps resting; nothing new after it ends", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        QuoteGate g = kOpen;
        g.event_budget_cents = 400;
        const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, g, kNow), kNow * kMs);
        orders.status("oid-1", cid, "resting", 100, 300, kNow, (kNow + 100) * kMs);   // one of four filled
        QuoteAction a = q.decide(w.at(kNow + 200), orders, g, kNow + 200);
        EQ(a.kind, QuoteAction::None);
        EQ(a.why, std::string(""));                          // still resting, nothing to do
        orders.status("oid-1", cid, "canceled", 100, 0, kNow, (kNow + 300) * kMs);
        a = q.decide(w.at(kNow + 3000), orders, g, kNow + 3000);
        EQ(a.kind, QuoteAction::None);
        EQ(a.why, std::string("filled in this event"));
    });

    test("no order when the account, feed, books, exchange, pause, window or calendar says no", [] {
        World w = quotable();
        Orders orders;
        auto why = [&](const World& world, QuoteGate g, int64_t now, QuoteSettings qs = {}, std::vector<int64_t> rel = {}) {
            Quoter q(qs, schedule(rel));
            const QuoteAction a = q.decide(world.at(now), orders, g, now);
            return a.kind == QuoteAction::None ? a.why : std::string("(acted)");
        };
        EQ(why(w, kOpen, kNow), std::string("(acted)"));
        EQ(why(w, {false, true, true, ""}, kNow), std::string("account not ready"));
        EQ(why(w, {true, false, true, ""}, kNow), std::string("market feed disconnected"));
        EQ(why(w, {true, true, false, ""}, kNow), std::string("exchange not trading"));
        World stale = w;
        stale.book_age_ms = 61'000;
        CHECK(why(stale, kOpen, kNow).find("no book messages") == 0);
        stale.book_age_ms = -1;
        CHECK(why(stale, kOpen, kNow).find("no book messages") == 0);
        QuoteSettings paused;   // a daily pause from 15:30 to 15:45 New York time, with a minute's margin
        paused.daily_pause = std::make_pair(15 * 3600 + 31 * 60, 15 * 3600 + 45 * 60);
        EQ(why(w, kOpen, kNow, paused), std::string("the exchange's daily pause"));
        EQ(why(w, kOpen, kNow - 2 * 60'000, paused), std::string("(acted)"));
        EQ(why(w, kOpen, kSettles - 3'700'000), std::string("before the window"));
        EQ(why(w, kOpen, kSettles - 600'000), std::string("cutoff"));
        World halted = w;
        halted.status = "halted";
        EQ(why(halted, kOpen, kNow), std::string("halted"));
        CHECK(why(w, kOpen, kNow, {}, {kSettles / 1000 - 1200}).find("scheduled release") == 0);
        Quoter old(QuoteSettings{}, Schedule({kSettles / 1000 - 86400}));   // a calendar that has run out
        const std::string ran_out = old.decide(w.at(kNow), orders, kOpen, kNow).why;
        CHECK(ran_out.find("release calendar has run out") == 0);
        if (ran_out.find("release calendar") != 0) std::printf("  got: %s\n", ran_out.c_str());
        World none = w;
        none.p(48800, 0.065);
        EQ(why(none, kOpen, kNow), std::string("no strike qualifies"));
    });

    test("waits on an order sent or unanswered, and never places a second", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const QuoteAction a = q.decide(w.at(kNow), orders, kOpen, kNow);
        orders.add(a.intent, kNow * kMs);
        orders.sent(a.intent.client_id, kNow * kMs);
        QuoteAction b = q.decide(w.at(kNow + 200), orders, kOpen, kNow + 200);
        EQ(b.kind, QuoteAction::None);
        CHECK(b.why.find("waiting for Kalshi's answer") == 0);
        orders.unknown(a.intent.client_id, kNow * kMs);
        b = q.decide(w.at(kNow + 400), orders, {false, false, false, ""}, kNow + 400);   // even with the gate shut: no ID to cancel by
        EQ(b.kind, QuoteAction::None);
        CHECK(b.why.find("waiting for Kalshi's answer") == 0);
    });

    test("a resting order is left alone, then canceled for margin, outbid, the gate or a new event", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, kOpen, kNow), kNow * kMs);
        QuoteAction b = q.decide(w.at(kNow + 200), orders, kOpen, kNow + 200);
        EQ(b.kind, QuoteAction::None);
        EQ(b.why, std::string(""));
        EQ(b.cid, cid);
        auto reason = [&](const World& world, QuoteGate g, int64_t now = kNow + 400) {
            const QuoteAction c = q.decide(world.at(now), orders, g, now);
            CHECK(c.kind == QuoteAction::Cancel || c.why.empty());
            if (c.kind == QuoteAction::Cancel) CHECK(c.cid == cid);
            return c.kind == QuoteAction::Cancel ? c.why : std::string();
        };
        World m = w;
        m.p(48800, 0.066);   // 7 < 6.6 + 0.5: under half the margin
        EQ(reason(m, kOpen), std::string("margin"));
        m.p(48800, 0.064);   // 7 >= 6.4 + 0.5: still within half the margin
        EQ(reason(m, kOpen), std::string(""));
        World o = w;
        o.ask(48800, 600);
        EQ(reason(o, kOpen), std::string("outbid"));
        EQ(reason(w, {false, true, true, ""}), std::string("account not ready"));
        EQ(reason(w, {true, true, false, ""}), std::string("exchange not trading"));
        EQ(reason(w, kOpen, kSettles - 600'000), std::string("cutoff"));
        World next = w;
        for (auto& mk : next.markets) mk.event = "KXBTCD-26DEC2717";
        Snapshot s = next.at(kNow + 400);
        s.event = "KXBTCD-26DEC2717";
        const QuoteAction c = q.decide(s, orders, kOpen, kNow + 400);
        EQ(c.kind, QuoteAction::Cancel);
        EQ(c.why, std::string("event over"));
    });

    test("the expiry is renewed 30 s before it lapses, never past the cutoff, and retried after a failure", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, kOpen, kNow), kNow * kMs);
        EQ(q.decide(w.at(kNow + 29'000), orders, kOpen, kNow + 29'000).kind, QuoteAction::None);
        QuoteAction r = q.decide(w.at(kNow + 30'000), orders, kOpen, kNow + 30'000);
        EQ(r.kind, QuoteAction::Renew);
        EQ(r.cid, cid);
        EQ(r.expire_s, kNow / 1000 + 90);
        q.renew_failed(cid, kNow + 30'000);
        EQ(q.decide(w.at(kNow + 34'000), orders, kOpen, kNow + 34'000).kind, QuoteAction::None);
        EQ(q.decide(w.at(kNow + 35'000), orders, kOpen, kNow + 35'000).kind, QuoteAction::Renew);
        q.renewed(cid, kNow / 1000 + 95);
        EQ(q.expiry(*orders.find(cid)), kNow / 1000 + 95);
        EQ(q.decide(w.at(kNow + 36'000), orders, kOpen, kNow + 36'000).kind, QuoteAction::None);
        // Near the cutoff the expiry stops at it, and once it is there no renewal is asked for.
        const int64_t cutoff_s = kSettles / 1000 - 600;
        q.renewed(cid, cutoff_s - 20);
        r = q.decide(w.at((cutoff_s - 40) * 1000), orders, kOpen, (cutoff_s - 40) * 1000);
        EQ(r.kind, QuoteAction::Renew);
        EQ(r.expire_s, cutoff_s);
        q.renewed(cid, cutoff_s);
        EQ(q.decide(w.at((cutoff_s - 20) * 1000), orders, kOpen, (cutoff_s - 20) * 1000).kind, QuoteAction::None);
    });

    test("a cancel is waited on, sent again after 5 s, and the next order waits 2 s after it lands", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, kOpen, kNow), kNow * kMs);
        orders.cancel_sent(cid, (kNow + 1000) * kMs);
        QuoteAction a = q.decide(w.at(kNow + 1200), orders, kOpen, kNow + 1200);
        EQ(a.kind, QuoteAction::None);
        CHECK(a.why.find("waiting for the cancel") == 0);
        a = q.decide(w.at(kNow + 6000), orders, kOpen, kNow + 6000);
        EQ(a.kind, QuoteAction::Cancel);
        EQ(a.why, std::string("cancel not confirmed"));
        orders.status("oid-1", cid, "canceled", 0, 0, 0, (kNow + 6500) * kMs);
        a = q.decide(w.at(kNow + 7000), orders, kOpen, kNow + 7000);
        EQ(a.kind, QuoteAction::None);
        EQ(a.why, std::string("waiting after the last order"));
        EQ(q.decide(w.at(kNow + 8500), orders, kOpen, kNow + 8500).kind, QuoteAction::Place);
    });

    test("after a fill the event takes no more orders; a rejection only waits; the cap and holds", [] {
        World w = quotable();
        Orders orders;
        {
            Quoter q(QuoteSettings{}, schedule());
            const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, kOpen, kNow), kNow * kMs);
            orders.fill("t1", "oid-1", cid, 100, 2, (kNow + 1000) * kMs);
            EQ(orders.find(cid)->state, State::Filled);
            const QuoteAction a = q.decide(w.at(kNow + 60'000), orders, kOpen, kNow + 60'000);
            EQ(a.kind, QuoteAction::None);
            EQ(a.why, std::string("filled in this event"));
        }
        {
            Orders o2;
            Quoter q(QuoteSettings{}, schedule());
            const QuoteAction a = q.decide(w.at(kNow), o2, kOpen, kNow);
            o2.add(a.intent, kNow * kMs);
            o2.sent(a.intent.client_id, kNow * kMs);
            o2.rejected(a.intent.client_id, "post only cross", kNow * kMs);
            EQ(q.decide(w.at(kNow + 1000), o2, kOpen, kNow + 1000).why, std::string("waiting after the last order"));
            EQ(q.decide(w.at(kNow + 2000), o2, kOpen, kNow + 2000).kind, QuoteAction::Place);
            q.hold(kEvent, kNow + 60'000, "risk check refused: event loss limit");
            EQ(q.decide(w.at(kNow + 3000), o2, kOpen, kNow + 3000).why, std::string("risk check refused: event loss limit"));
            EQ(q.decide(w.at(kNow + 60'000), o2, kOpen, kNow + 60'000).kind, QuoteAction::Place);
        }
        {
            Orders o3;
            QuoteSettings qs;
            qs.max_orders = 2;
            Quoter q(qs, schedule());
            int64_t t = kNow;
            for (int k = 0; k < 2; ++k, t += 5000) {
                const QuoteAction a = q.decide(w.at(t), o3, kOpen, t);
                EQ(a.kind, QuoteAction::Place);
                o3.add(a.intent, t * kMs);
                o3.sent(a.intent.client_id, t * kMs);
                o3.rejected(a.intent.client_id, "post only cross", t * kMs);
            }
            CHECK(q.decide(w.at(t), o3, kOpen, t).why.find("limit of 2 orders") != std::string::npos);
        }
    });

    test("E10-M: a YES bid on the favorite, in its own window, keeping off E9-M's strikes", [] {
        // 48,200 bid at 88 cents with p1 92%; 48,800 offered at 15 cents with p1 12% (3 cents over: second best).
        World w({48200, 48800});
        w.bid(48200, 8800), w.p(48200, 0.92);
        w.ask(48800, 1500), w.p(48800, 0.12);
        Quoter q(e10m_settings(), schedule());
        Orders orders;
        const int64_t t = kSettles - 2'400'000;   // 40 minutes before settlement
        const QuoteAction a = q.decide(w.at(t), orders, kOpen, t);
        EQ(a.kind, QuoteAction::Place);
        EQ(a.intent.ticker, w.ticker(48200));
        CHECK(a.intent.side == Buy::Yes);
        EQ(a.intent.price_e4, int64_t(8800));
        EQ(yes_price_e4(a.intent), int64_t(8800));
        EQ(a.intent.count_e2, int64_t(100));   // 88 cents and a cent of fee fit in $1
        CHECK(a.intent.client_id.rfind("e10m-", 0) == 0);
        CHECK(a.intent.reason.rfind("E10-M: 1 at YES bid 88 c", 0) == 0);
        EQ(a.intent.expire_s, t / 1000 + 60);
        const std::string body = create_order_body(a.intent, "g1");
        CHECK(body.find("\"side\":\"bid\"") != std::string::npos);
        CHECK(body.find("\"price\":\"0.8800\"") != std::string::npos);
        const std::string line = quote_log_head(t, w.at(t), a) + quote_log_tail(a, "");
        CHECK(line.find(",88.00,yes,") != std::string::npos);
        // Its window ends 30 minutes before settlement, and an expiry never passes that.
        EQ(q.decide(w.at(kNow), orders, kOpen, kNow).why, std::string("cutoff"));
        const int64_t late = kSettles - 1'830'000;
        EQ(q.decide(w.at(late), orders, kOpen, late).intent.expire_s, kSettles / 1000 - 1800);
        // A strike E9-M holds is skipped; with the bid taken too, nothing qualifies.
        QuoteGate g = kOpen;
        g.taken = {w.ticker(48200)};
        g.taken_by = "E9-M";
        const QuoteAction b = q.decide(w.at(t), orders, g, t);
        EQ(b.intent.ticker, w.ticker(48800));
        CHECK(b.intent.side == Buy::No);
        EQ(b.intent.price_e4, int64_t(8500));
        g.taken.insert(w.ticker(48800));
        EQ(q.decide(w.at(t), orders, g, t).why, std::string("no strike qualifies"));
        // Its resting bid is canceled once E9-M takes the strike.
        const std::string cid = rest_it(orders, a, t * kMs);
        g.taken = {w.ticker(48200)};
        const QuoteAction c = q.decide(w.at(t + 200), orders, g, t + 200);
        EQ(c.kind, QuoteAction::Cancel);
        EQ(c.cid, cid);
        EQ(c.why, std::string("E9-M holds this strike"));
        // E9-M's quoter doesn't see E10-M's order, and E10-M's doesn't see E9-M's.
        Quoter e9(QuoteSettings{}, schedule());
        CHECK(!e9.ours(*orders.find(cid)));
        EQ(e9.decide(w.at(t + 200), orders, kOpen, t + 200).kind, QuoteAction::Place);
        Orders theirs;
        rest_it(theirs, e9.decide(w.at(t + 200), Orders{}, kOpen, t + 200), (t + 200) * kMs, "oid-2");
        EQ(q.decide(w.at(t + 400), theirs, kOpen, t + 400).kind, QuoteAction::Place);
    });

    test("E10-M: a bid is canceled when p1 falls, when outbid, or on events settling 8 a.m. to noon", [] {
        World w({48200});
        w.bid(48200, 8800), w.p(48200, 0.92);
        Quoter q(e10m_settings(), schedule());
        Orders orders;
        const int64_t t = kSettles - 2'400'000;
        rest_it(orders, q.decide(w.at(t), orders, kOpen, t), t * kMs);
        EQ(q.decide(w.at(t + 200), orders, kOpen, t + 200).kind, QuoteAction::None);
        World m = w;
        m.p(48200, 0.884);
        EQ(q.decide(m.at(t + 200), orders, kOpen, t + 200).why, std::string("margin"));
        World o = w;
        o.bid(48200, 8900);
        EQ(q.decide(o.at(t + 200), orders, kOpen, t + 200).why, std::string("outbid"));
        Snapshot nine = w.at(t + 200);
        nine.settles_ms = kSettles - 7 * 3'600'000;   // 9 a.m. in New York
        nine.at_ms = nine.settles_ms - 2'400'000;
        nine.event = kEvent;
        CHECK(q.decide(nine, orders, kOpen, nine.at_ms).why.find("9:00 New York time are not quoted") != std::string::npos);
    });

    test("client IDs are unique and only ours are touched", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        Intent hand;
        hand.client_id = "demo-1-abc";
        hand.ticker = w.ticker(48800);
        hand.event = kEvent;
        hand.price_e4 = 100;
        hand.count_e2 = 100;
        hand.rest = true;
        orders.add(hand, kNow * kMs);
        orders.sent(hand.client_id, kNow * kMs);
        const QuoteAction a = q.decide(w.at(kNow), orders, kOpen, kNow);
        EQ(a.kind, QuoteAction::Place);   // another program's order is the account check's business, not the quoter's
        const QuoteAction b = q.decide(w.at(kNow), Orders{}, kOpen, kNow);
        CHECK(a.intent.client_id != b.intent.client_id);
    });
}

static size_t columns(const std::string& line) {
    size_t n = 1;
    bool quoted = false;
    for (char c : line) {
        if (c == '"') quoted = !quoted;
        else if (c == ',' && !quoted) ++n;
    }
    return n;
}

static void note_tests() {
    test("notes: the journal's past is learned silently; resting, a fill and its three marks are noted", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        Intent old;
        old.client_id = "e9m-1-1";
        old.ticker = w.ticker(48800);
        old.event = kEvent;
        old.side = Buy::No;
        old.price_e4 = 9300;
        old.count_e2 = 100;
        old.rest = true;
        orders.add(old, 1);
        orders.sent(old.client_id, 1);
        orders.rejected(old.client_id, "post only cross", 1);
        EQ(q.notes(w.at(kNow), orders, kNow).size(), size_t(0));

        const std::string cid = rest_it(orders, q.decide(w.at(kNow), orders, kOpen, kNow + 5000), (kNow + 5000) * kMs);
        auto n = q.notes(w.at(kNow + 5200), orders, kNow + 5200);
        EQ(n.size(), size_t(1));
        EQ(n[0].what, std::string("resting"));
        EQ(n[0].cid, cid);
        EQ(n[0].price_e4, int64_t(700));
        CHECK(std::fabs(n[0].p1 - 0.04) < 1e-12);
        EQ(q.notes(w.at(kNow + 5400), orders, kNow + 5400).size(), size_t(0));

        orders.fill("t1", "oid-1", cid, 100, 200, (kNow + 6000) * kMs);
        n = q.notes(w.at(kNow + 6100), orders, kNow + 6100);
        EQ(n.size(), size_t(1));
        EQ(n[0].what, std::string("filled"));
        EQ(n[0].detail, std::string("fees 2.00 c"));   // 200 ten-thousandths of a dollar
        EQ(q.notes(w.at(kNow + 15'000), orders, kNow + 15'000).size(), size_t(0));
        World later = w;
        later.p(48800, 0.05);
        n = q.notes(later.at(kNow + 16'000), orders, kNow + 16'000);
        EQ(n.size(), size_t(1));
        EQ(n[0].what, std::string("mark10"));
        CHECK(std::fabs(n[0].p1 - 0.05) < 1e-12);
        n = q.notes(w.at(kNow + 400'000), orders, kNow + 400'000);   // both late marks at once
        EQ(n.size(), size_t(2));
        EQ(n[0].what, std::string("mark60"));
        EQ(n[1].what, std::string("mark300"));
        EQ(q.notes(w.at(kNow + 500'000), orders, kNow + 500'000).size(), size_t(0));
    });

    test("log lines have the header's columns", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        const QuoteAction a = q.decide(w.at(kNow), orders, kOpen, kNow);
        const size_t want = columns(std::string(kQuoteLogHeader).substr(0, std::string(kQuoteLogHeader).size() - 1));
        EQ(want, size_t(21));
        const std::string line = quote_log_head(kNow, w.at(kNow), a) + quote_log_tail(a, "accepted in 80 ms, \"quoted\"");
        EQ(columns(line.substr(0, line.size() - 1)), want);
        CHECK(line.find(",place,") != std::string::npos);
        CHECK(line.find(",7.00,no,") != std::string::npos);   // the YES price in cents and the side the order buys
        QuoteNote n{kNow, kEvent, "e9m-1", w.ticker(48800), "mark60", 700, Buy::No, 0.05, 48500, 600, 700, "60 s after the fill"};
        const std::string nl = quote_log_line(n);
        EQ(columns(nl.substr(0, nl.size() - 1)), want);
    });
}

static void message_tests() {
    test("amend body: the order's own price and whole size, a new expiry", [] {
        Order o;
        o.intent.client_id = "e9m-5-1";
        o.intent.ticker = "KXBTCD-26DEC2716-T48800.00";
        o.intent.side = Buy::No;
        o.intent.price_e4 = 9300;
        o.intent.count_e2 = 100;
        o.remaining_e2 = 100;
        EQ(amend_expiry_body(o, 1798403460),
           std::string("{\"ticker\":\"KXBTCD-26DEC2716-T48800.00\",\"side\":\"ask\",\"price\":\"0.0700\",\"count\":\"1.00\","
                       "\"expiration_time\":1798403460,\"client_order_id\":\"e9m-5-1\"}"));
        auto a = parse_amended("{\"order_id\":\"abc\",\"ts_ms\":1798403400123,\"client_order_id\":\"e9m-5-1\"}");
        CHECK(a && a->order_id == "abc" && a->ts_ms == 1798403400123);
        CHECK(!parse_amended("{\"error\":{\"code\":\"not_found\"}}"));
        EQ(reply_code("{\"error\":{\"code\":\"AMEND_ORDER_NO_OP\",\"message\":\"x\"}}"), std::string("AMEND_ORDER_NO_OP"));
    });

    test("exchange status: trading only when the exchange and trading are both active", [] {
        EQ(parse_trading_active("{\"exchange_active\":true,\"trading_active\":true}"), std::optional<bool>(true));
        EQ(parse_trading_active("{\"exchange_active\":true,\"trading_active\":false,\"exchange_estimated_resume_time\":null}"),
           std::optional<bool>(false));
        EQ(parse_trading_active("{\"exchange_active\":false,\"trading_active\":true}"), std::optional<bool>(false));
        CHECK(!parse_trading_active("{\"trading_active\":true}"));
        CHECK(!parse_trading_active("not json"));
    });
}

// One of our orders on `event`, resting at Kalshi as a NO bid at `no_e4`, with `filled_e2` of it filled.
static std::string filled_order(Orders& orders, const std::string& event, const std::string& ticker, int64_t price_e4, int64_t filled_e2,
                                int64_t fee_e4 = 0, const std::string& cid = "e9m-1-1", Buy side = Buy::No) {
    Intent i;
    i.client_id = cid;
    i.ticker = ticker;
    i.event = event;
    i.side = side;
    i.price_e4 = price_e4;
    i.count_e2 = 100;
    i.rest = true;
    orders.add(i, 1);
    orders.sent(cid, 2);
    orders.created(cid, "oid-" + cid, 0, 100, 3);
    if (filled_e2 > 0) orders.fill("t-" + cid, "oid-" + cid, cid, filled_e2, fee_e4, 4);
    if (filled_e2 < 100) {
        orders.cancel_sent(cid, 5);
        orders.status("oid-" + cid, cid, "canceled", filled_e2, 0, 6, 6);
    }
    return cid;
}

static void stop_tests() {
    const int64_t close = kSettles / 1000;   // KXBTCD-26DEC2716: 4 p.m. New York, December 27
    const std::string t1 = kEvent + "-T48749.99", t2 = kEvent + "-T48999.99";

    test("an event's result: $1 a contract if the side bought won, less its price and fees", [&] {
        Orders orders;
        filled_order(orders, kEvent, t1, 8900, 100);
        auto r = event_result(orders, kEvent, {{t1, false}});   // NO won: +11 cents
        CHECK(r.has_value());
        EQ(r->pnl_e6, int64_t(110'000));
        EQ(r->close_s, close);
        CHECK(r->detail.find("bought NO x1.00 at 0.8900") != std::string::npos);
        EQ(event_result(orders, kEvent, {{t1, true}})->pnl_e6, int64_t(-890'000));   // YES won: the 89 cents are lost
        CHECK(!event_result(orders, kEvent, {{t2, true}}));                            // its market's result unknown
        CHECK(!event_result(orders, "KXBTCD-26DEC2717", {}));                          // nothing filled there
        Orders part;
        filled_order(part, kEvent, t1, 8900, 81, 100);   // 0.81 contracts filled, with a cent of fees
        EQ(event_result(part, kEvent, {{t1, false}})->pnl_e6, int64_t(1100 * 81 - 10'000));
        Orders two;   // two orders, two markets
        filled_order(two, kEvent, t1, 8900, 100, 0, "e9m-1-1");
        filled_order(two, kEvent, t2, 9500, 100, 0, "e9m-1-2");
        EQ(filled_tickers(two, kEvent), (std::set<std::string>{t1, t2}));
        EQ(event_result(two, kEvent, {{t1, true}, {t2, false}})->pnl_e6, int64_t(-890'000 + 50'000));
    });

    test("which events wait for a result, and when the journal may forget one", [&] {
        Orders orders;
        filled_order(orders, kEvent, t1, 8900, 100);
        filled_order(orders, "KXBTCD-26DEC2715", "KXBTCD-26DEC2715-T48749.99", 9000, 0, 0, "e9m-1-2");   // never filled
        EQ(unresolved(orders, {}, close - 1).size(), size_t(0));   // not settled yet
        auto u = unresolved(orders, {}, close);
        EQ(u.size(), size_t(1));
        EQ(u.begin()->first, kEvent);
        EQ(u.begin()->second, close);
        Results results;
        results[kEvent]["e9m"] = EventResult{close, 110'000, ""};
        EQ(unresolved(orders, results, close + 60).size(), size_t(0));
        // Each strategy's result is its own: E10-M's fill on the event still waits for E10-M's result.
        Orders both = orders;
        filled_order(both, kEvent, t1, 7000, 100, 0, "e10m-1-3", Buy::Yes);
        EQ(filled_strategies(both, kEvent), (std::set<std::string>{"e9m", "e10m"}));
        EQ(unresolved(both, results, close + 60).size(), size_t(1));
        EQ(unresolved(both, results, close + 60, "e10m").size(), size_t(1));
        EQ(unresolved(both, results, close + 60, "e9m").size(), size_t(0));
        EQ(forgettable(both, results, true, close + 601), (std::vector<std::string>{"KXBTCD-26DEC2715"}));
        EQ(event_result(both, kEvent, {{t1, false}}, "e10m")->pnl_e6, int64_t(-700'000));   // its YES bid at 70 lost
        EQ(event_result(both, kEvent, {{t1, false}}, "e9m")->pnl_e6, int64_t(110'000));
        EQ(event_result(both, kEvent, {{t1, false}})->pnl_e6, int64_t(110'000 - 700'000));
        // Ten minutes after settlement, an event is forgotten; one with a fill only once its result is recorded.
        EQ(forgettable(orders, {}, false, close + 601), (std::vector<std::string>{"KXBTCD-26DEC2715", kEvent}));
        EQ(forgettable(orders, {}, true, close + 601), (std::vector<std::string>{"KXBTCD-26DEC2715"}));
        EQ(forgettable(orders, results, true, close + 601), (std::vector<std::string>{"KXBTCD-26DEC2715", kEvent}));
        EQ(forgettable(orders, results, true, close + 599), (std::vector<std::string>{"KXBTCD-26DEC2715"}));
    });

    test("New York days: the event settling at midnight opens the next one, across a clock change", [] {
        EQ(ny_day(kSettles / 1000), int64_t(20261227));
        EQ(next_ny_midnight(kSettles / 1000), ny_to_utc("2026-12-28", "00:00"));
        EQ(ny_day(ny_to_utc("2026-12-28", "00:00")), int64_t(20261228));
        EQ(ny_day(ny_to_utc("2026-12-28", "00:00") - 1), int64_t(20261227));
        EQ(next_ny_midnight(ny_to_utc("2026-12-28", "00:00")), ny_to_utc("2026-12-29", "00:00"));
        // March 8, 2026 lasts 23 hours in New York, November 1 lasts 25
        const int64_t mar8 = ny_to_utc("2026-03-08", "00:00"), nov1 = ny_to_utc("2026-11-01", "00:00");
        EQ(next_ny_midnight(mar8 + 12 * 3600) - mar8, int64_t(23 * 3600));
        EQ(next_ny_midnight(nov1 + 23 * 3600) - nov1, int64_t(25 * 3600));   // 22:00 local, after the extra hour
        EQ(signed_dollars(110'000), std::string("+$0.11"));
        EQ(signed_dollars(-3'124'999), std::string("-$3.12"));
        EQ(signed_dollars(-3'125'000), std::string("-$3.13"));
        EQ(signed_dollars(4'000), std::string("$0.00"));
    });

    test("the daily pause at -$3 today, until New York midnight; the total stop at -$10", [] {
        const int64_t d27 = ny_to_utc("2026-12-27", "00:00"), d28 = ny_to_utc("2026-12-28", "00:00");
        auto at = [](int64_t c, int64_t e6) { return EventResult{c, e6, ""}; };
        Results r;
        r["KXBTCD-26DEC2714"]["e9m"] = at(d27 + 14 * 3600, -1'500'000);
        r["KXBTCD-26DEC2715"]["e9m"] = at(d27 + 15 * 3600, -1'490'000);
        StopSettings at25;
        at25.basis_e6 = 25'000'000;   // a $25 account: 12% and 40% are $3 and $10
        EQ(at25.day_pause_e6(), int64_t(3'000'000));
        EQ(at25.total_stop_e6(), int64_t(10'000'000));
        CHECK(stop_state(r, {}, d27 + 15 * 3600 + 120).why.find("unknown") != std::string::npos);   // no basis: no quotes
        StopState st = stop_state(r, {}, d27 + 15 * 3600 + 120, at25);
        EQ(st.day_e6, int64_t(-2'990'000));
        CHECK(!st.paused && !st.stopped && st.why.empty());
        r["KXBTCD-26DEC2716"]["e9m"] = at(d27 + 16 * 3600, -10'000);   // exactly -$3.00 today
        st = stop_state(r, {}, d27 + 16 * 3600 + 60, at25);
        CHECK(st.paused && !st.stopped);
        EQ(st.pause_until_s, d28);
        CHECK(st.why.find("daily loss pause: -$3.00 realized today") != std::string::npos);
        st = stop_state(r, {}, d28, at25);   // midnight: a new day
        CHECK(!st.paused && st.why.empty());
        EQ(st.day_e6, int64_t(0));
        EQ(st.total_e6, int64_t(-3'000'000));
        // the event settling at midnight counts on the new day: -$2.50 then is no pause
        r["KXBTCD-26DEC2800"]["e9m"] = at(d28, -2'500'000);
        st = stop_state(r, {}, d28 + 1800, at25);
        EQ(st.day_e6, int64_t(-2'500'000));
        CHECK(!st.paused);
        // the total reaches -$10 on a quiet day: the stop
        r["KXBTCD-26DEC2810"]["e9m"] = at(d28 + 10 * 3600, -100'000);
        r["KXBTCD-26DEC2905"]["e9m"] = at(d28 + 29 * 3600, -4'400'000);
        st = stop_state(r, {}, d28 + 30 * 3600, at25);
        EQ(st.total_e6, int64_t(-10'000'000));
        CHECK(st.stopped && !st.paused);
        CHECK(st.why.find("total loss stop: -$10.00 realized in total") != std::string::npos);
        StopSettings loose = at25;
        loose.total_stop_pct = 80;
        CHECK(stop_state(r, {}, d28 + 30 * 3600, loose).paused);   // without the stop, that day's -$4.40 pauses
        StopSettings at100;
        at100.basis_e6 = 100'000'000;   // $100: the same results are far from its $12 pause and $40 stop
        st = stop_state(r, {}, d28 + 30 * 3600, at100);
        CHECK(!st.paused && !st.stopped && st.why.empty());
        // Each strategy's stops count only its own results (Decision 94).
        r["KXBTCD-26DEC2906"]["e10m"] = at(d28 + 30 * 3600, -500'000);
        EQ(stop_state(r, {}, d28 + 30 * 3600 + 60, at25).total_e6, int64_t(-10'000'000));
        StopSettings e10m = at25;
        e10m.strategy = "e10m";
        st = stop_state(r, {}, d28 + 30 * 3600 + 60, e10m);
        EQ(st.total_e6, int64_t(-500'000));
        EQ(st.day_e6, int64_t(-500'000));
        CHECK(!st.paused && !st.stopped && st.why.empty());
    });

    test("a result still unknown 30 minutes after its event's close stops quotes", [] {
        const std::map<std::string, int64_t> waiting{{"KXBTCD-26DEC2716", 1000}};
        StopSettings at25;
        at25.basis_e6 = 25'000'000;
        EQ(stop_state({}, waiting, 1000 + 1799, at25).why, std::string(""));
        CHECK(stop_state({}, waiting, 1000 + 1800, at25).why.find("result of KXBTCD-26DEC2716 is still unknown 30 minutes") != std::string::npos);
    });

    test("results go in the journal, are replayed, and the first for an event stands", [&] {
        char path[] = "/tmp/quoter_tests_journal_XXXXXX";
        const int fd = mkstemp(path);
        CHECK(fd >= 0);
        ::close(fd);
        {
            Ledger l(path);
            CHECK(!l.keeps_until_result());
            CHECK(l.result(kEvent, "e9m", EventResult{close, -890'000, "e9m-1-1 bought NO, \"YES\" won"}, 10));
            CHECK(!l.result(kEvent, "e9m", EventResult{close, 110'000, "again"}, 11));
            CHECK(l.result(kEvent, "e10m", EventResult{close, 300'000, "e10m-1-1 bought YES"}, 12));   // another strategy's
            EQ(l.results().size(), size_t(1));
            EQ(l.result_count(), size_t(2));
        }
        {
            // A journal from before there were two strategies: its results were E9-M's.
            std::FILE* f = std::fopen(path, "a");
            std::fputs("{\"ns\":13,\"k\":\"result\",\"event\":\"KXBTCD-26DEC2715\",\"close\":5,\"pnl\":-1,\"detail\":\"old\"}\n", f);
            std::fclose(f);
        }
        Ledger again(path);
        EQ(again.results().size(), size_t(2));
        EQ(again.result_count(), size_t(3));
        EQ(again.results().at(kEvent).at("e9m").pnl_e6, int64_t(-890'000));
        EQ(again.results().at(kEvent).at("e9m").close_s, close);
        EQ(again.results().at(kEvent).at("e9m").detail, std::string("e9m-1-1 bought NO, \"YES\" won"));
        EQ(again.results().at(kEvent).at("e10m").pnl_e6, int64_t(300'000));
        EQ(again.results().at("KXBTCD-26DEC2715").at("e9m").pnl_e6, int64_t(-1));
        std::remove(path);
    });

    test("the loss stops cancel a resting order and block new ones", [] {
        World w = quotable();
        Quoter q(QuoteSettings{}, schedule());
        Orders orders;
        QuoteGate g = kOpen;
        QuoteAction a = q.decide(w.at(kNow), orders, g, kNow);
        EQ(a.kind, QuoteAction::Place);
        rest_it(orders, a, kNow * kMs);
        g.stop = "the daily loss pause: test";
        QuoteAction b = q.decide(w.at(kNow + 200), orders, g, kNow + 200);
        EQ(b.kind, QuoteAction::Cancel);
        EQ(b.why, g.stop);
        orders.cancel_sent(b.cid, (kNow + 200) * kMs);
        orders.status("oid-1", b.cid, "canceled", 0, 0, kNow + 300, (kNow + 300) * kMs);
        QuoteAction c = q.decide(w.at(kNow + 10'000), orders, g, kNow + 10'000);
        EQ(c.kind, QuoteAction::None);
        EQ(c.why, g.stop);
        g.stop.clear();
        EQ(q.decide(w.at(kNow + 10'000), orders, g, kNow + 10'000).kind, QuoteAction::Place);   // resumes when it clears
    });

    test("a market's result counts once determined; settlements read", [] {
        auto m = parse_market_result(R"({"market":{"ticker":"T","status":"determined","result":"no","settlement_ts":null}})");
        CHECK(m.has_value());
        EQ(yes_won(*m), std::optional<bool>(false));
        EQ(yes_won(*parse_market_result(R"({"market":{"status":"finalized","result":"yes"}})")), std::optional<bool>(true));
        CHECK(!yes_won(*parse_market_result(R"({"market":{"status":"closed","result":""}})")));
        CHECK(!yes_won(*parse_market_result(R"({"market":{"status":"disputed","result":"no"}})")));
        CHECK(!parse_market_result("{}"));
        std::string cursor = "x";
        auto s = parse_settlements(R"({"settlements":[{"ticker":"T","event_ticker":"E","market_result":"no","yes_count_fp":"0.00",
            "yes_total_cost_dollars":"0.0000","no_count_fp":"1.00","no_total_cost_dollars":"0.8900","revenue":100,
            "revenue_dollars":"1.0000","fee_cost":"0.0000","settled_time":"2026-12-30T19:02:03Z","exchange_index":2}],"cursor":""})", &cursor);
        EQ(s.size(), size_t(1));
        EQ(cursor, std::string(""));
        EQ(s[0].no_e2, int64_t(100));
        EQ(s[0].no_cost_e6, int64_t(890'000));
        EQ(settlement_pnl_e6(s[0]), int64_t(110'000));
        EQ(s[0].settled_ms, int64_t(1798657323000));
    });
}

int main() {
    decision_tests();
    note_tests();
    message_tests();
    stop_tests();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
