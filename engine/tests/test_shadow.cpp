// Tests for E9-M's quoting rule and the shadow quoter, on hand-made snapshots: build/shadow_tests
#include "maker.hpp"
#include "shadow.hpp"
#include <pricing_core/market_fit.hpp>
#include <algorithm>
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
#define NEAR(a, b, tol) do { ++checks; double va = (a), vb = (b); if (!(std::fabs(va - vb) <= (tol))) { ++failures; \
    std::printf("  FAILED %s:%d: %s = %.10g, expected %.10g\n", __FILE__, __LINE__, #a, va, vb); } } while (0)
static void test(const char* name, const std::function<void()>& f) {
    int before = failures;
    f();
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

constexpr int64_t kSettles = 1798405200000;  // 2026-12-27 21:00 UTC
const std::string kEvent = "KXBTCD-26DEC2716";
constexpr double kInf = std::numeric_limits<double>::infinity();

// One event's strikes, with p1 and the book for each set by hand. Mean 48,500, width $150, BTC volatility $3 a
// square-root second, normal shape: easy numbers for the margin.
struct World {
    std::vector<MarketInfo> markets;
    std::vector<double> p1;
    std::vector<std::optional<BookQuote>> books;
    Distribution dist;
    std::string status = "ok", why;
    double center = 48500;
    int64_t center_age_ms = 0;

    explicit World(std::vector<double> strikes) {
        for (double k : strikes) {
            MarketInfo m;
            char t[64];
            std::snprintf(t, sizeof t, "%s-T%.2f", kEvent.c_str(), k);
            m.ticker = t;
            m.event = kEvent;
            m.strike = k;
            m.close_ms = kSettles;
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
    void ask(double k, int64_t ask_e4, int64_t size_e2 = 10000, int64_t bid_e4 = -1) {
        books[at_strike(k)] = BookQuote{bid_e4 < 0 ? ask_e4 - 100 : bid_e4, ask_e4, 100, size_e2};
    }
    void p(double k, double v) { p1[at_strike(k)] = v; }
    const std::string& ticker(double k) const { return markets[at_strike(k)].ticker; }

    Snapshot at(int64_t t) const {
        Snapshot s;
        s.at_ms = t;
        s.settles_ms = kSettles;
        s.event = kEvent;
        s.status = status;
        s.why = why;
        s.center = center;
        s.center_age_ms = center_age_ms;
        s.dist = dist;
        s.dist->tau_s = double(kSettles - t) / 1000;
        for (size_t i = 0; i < markets.size(); ++i) s.strikes.push_back({&markets[i], p1[i], books[i]});
        return s;
    }
};

static Trade buy_yes(const std::string& ticker, int64_t price_e4, int64_t count_e2, int64_t ts, bool taker_yes = true) {
    return Trade{ticker, price_e4, count_e2, taker_yes, ts};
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

static void rule_tests() {
    const MakerSettings ms;

    test("margin: delta, BTC volatility and the 1 cent floor", [&] {
        World w({48800});
        const Margin g = margin(w.dist, 48500, 48800, 0.2, ms);
        NEAR(g.delta, pricing::shape_pdf(-2, kInf) / 150, 1e-12);
        NEAR(g.dollar_vol, 3.0, 1e-9);
        NEAR(g.m, 0.01, 1e-12);  // 2 x 0.00036 x 3 x sqrt(1.2) = 0.0024, under the floor
        // Near settlement the width is small and the move during L + D dominates.
        w.dist.width = w.dist.sd = 20;
        const Margin n = margin(w.dist, 48500, 48520, 0.2, ms);
        NEAR(n.m, 2 * pricing::shape_pdf(-1, kInf) / 20 * 3 * std::sqrt(1.2), 1e-12);
        CHECK(n.m > 0.05);
        // The width correction scales the volatility with it.
        w.dist.sd = 100;
        w.dist.width = 150;
        NEAR(margin(w.dist, 48500, 48800, 0.2, ms).dollar_vol, 4.5, 1e-9);
    });

    test("data delay is the index's age plus the time between decisions", [&] {
        World w({48800});
        w.center_age_ms = 300;
        NEAR(data_delay_s(w.at(kSettles - 3'000'000), 0.2), 0.5, 1e-12);
    });

    test("quoting is allowed from 60 to 10 minutes before settlement, when the forecast is ok", [&] {
        World w({48800});
        EQ(quote_blocked(w.at(kSettles - 3'600'000), ms), std::string(""));
        EQ(quote_blocked(w.at(kSettles - 600'001), ms), std::string(""));
        EQ(quote_blocked(w.at(kSettles - 600'000), ms), std::string("cutoff"));
        w.status = "halted";
        w.why = "release hour";
        EQ(quote_blocked(w.at(kSettles - 3'000'000), ms), std::string("release hour"));
        Snapshot none = World({48800}).at(kSettles - 3'000'000);
        none.event.clear();
        EQ(quote_blocked(none, ms), std::string("no markets for this hour"));
    });

    test("choose: above the expected settlement, 3 to 20 cents, the largest margin, ties to the lower strike", [&] {
        World w({48400, 48600, 48700, 48800, 48900, 49000});
        w.ask(48400, 1000); w.p(48400, 0.01);   // below the mean
        w.ask(48600, 2500); w.p(48600, 0.10);   // ask above 20 cents
        w.ask(48700, 1000); w.p(48700, 0.07);   // 3 cents over p1
        w.ask(48800, 800, 12345); w.p(48800, 0.04);  // 4 cents over p1: the best
        w.ask(48900, 200); w.p(48900, 0.001);   // ask below 3 cents
        w.books[w.at_strike(49000)].reset(); w.p(49000, 0.0001);  // untrusted book
        auto c = choose(w.at(kSettles - 3'000'000), 0.2, ms);
        CHECK(c.has_value());
        if (c) {
            EQ(w.markets[c->strike].strike, 48800.0);
            EQ(c->ask_e4, int64_t(800));
            EQ(c->ask_size_e2, int64_t(12345));
            NEAR(c->p1, 0.04, 1e-12);
        }
        w.ask(48700, 1100);  // now also 4 cents over p1
        c = choose(w.at(kSettles - 3'000'000), 0.2, ms);
        CHECK(c && w.markets[c->strike].strike == 48700.0);
        w.p(48700, 0.105); w.p(48800, 0.075);  // half a cent: under the margin
        CHECK(!choose(w.at(kSettles - 3'000'000), 0.2, ms));
        World at_mean({48500});
        at_mean.ask(48500, 1000); at_mean.p(48500, 0.01);
        CHECK(!choose(at_mean.at(kSettles - 3'000'000), 0.2, ms));  // strictly above the mean only
    });

    test("cancel: data, cutoff, margin below half, outbid; an emptied level is no reason", [&] {
        World w({48800});
        w.ask(48800, 800); w.p(48800, 0.04);
        const std::string t = w.ticker(48800);
        const int64_t now = kSettles - 3'000'000;
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string(""));
        w.p(48800, 0.074);  // 7.4 + 0.5 < 8: keep
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string(""));
        w.p(48800, 0.076);  // 7.6 + 0.5 > 8
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string("margin"));
        w.p(48800, 0.04);
        w.ask(48800, 700);
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string("outbid"));
        w.ask(48800, 900);  // everyone at 8 cents left: ours would be alone at the front
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string(""));
        EQ(cancel_reason(w.at(kSettles - 600'000), t, 800, 0.2, ms), std::string("cutoff"));
        w.books[0].reset();
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string("data"));
        w.ask(48800, 800);
        w.status = "off";
        EQ(cancel_reason(w.at(now), t, 800, 0.2, ms), std::string("data"));
        EQ(cancel_reason(World({48800}).at(now), "KXBTCD-OTHER", 800, 0.2, ms), std::string("data"));
    });
}

static void shadow_tests() {
    const ShadowSettings set;  // L = 1 s, decisions every 0.2 s, 0.5 s wait for late trades
    const int64_t t0 = kSettles - 3'000'000;

    test("trades and results parse from the recorder's lines", [] {
        const std::string line =
            R"({"r":1798488000265935923,"c":1,"d":{"type":"trade","sid":2,"seq":1308571,"msg":{"trade_id":"x",)"
            R"("market_ticker":"KXBTCD-26DEC2816-T48799.99","yes_price_dollars":"0.0800","no_price_dollars":"0.9200",)"
            R"("count_fp":"10.00","taker_side":"yes","taker_outcome_side":"yes","taker_book_side":"bid",)"
            R"("is_block_trade":false,"ts":1798488000,"ts_ms":1798488000171},"sending_ts_ms":1798488000261} })";
        auto t = parse_trade(line);
        CHECK(t.has_value());
        if (t) {
            EQ(t->ticker, std::string("KXBTCD-26DEC2816-T48799.99"));
            EQ(t->yes_e4, int64_t(800));
            EQ(t->count_e2, int64_t(1000));
            CHECK(t->taker_yes);
            EQ(t->ts_ms, int64_t(1798488000171));
        }
        std::string no = line;
        no.replace(no.find("\"taker_side\":\"yes\""), 18, "\"taker_side\":\"no\"");
        CHECK(parse_trade(no) && !parse_trade(no)->taker_yes);
        std::string secs = line;
        secs.replace(secs.find(",\"ts_ms\":1798488000171"), 22, "");
        CHECK(parse_trade(secs) && parse_trade(secs)->ts_ms == 1798488000000);
        CHECK(!parse_trade(R"({"r":1,"c":1,"d":{"type":"ticker","msg":{}}})"));
        CHECK(!parse_trade("not json"));

        const std::string det =
            R"({"r":1,"c":1,"d":{"type":"market_lifecycle_v2","sid":3,"seq":1,"msg":{"market_ticker":"KXBTCD-26DEC2816-T40099.99",)"
            R"("determination_ts":1798491679,"result":"yes","settlement_value":"1.0000","event_type":"determined"}}})";
        auto r = parse_result(det);
        CHECK(r && r->first == "KXBTCD-26DEC2816-T40099.99" && r->second);
        std::string settled = det;
        settled.replace(settled.find("determined"), 10, "settled");
        CHECK(!parse_result(settled));
    });

    // A world with one good strike: 48,800 offered at 8 cents (100 contracts), p1 4%.
    auto good = [] {
        World w({48800});
        w.ask(48800, 800, 10000);
        w.p(48800, 0.04);
        return w;
    };

    test("generous: the first YES-taking trade at our price after the order is live fills it", [&] {
        World w = good();
        ShadowQuoter q(FillModel::generous, set, kSettles);
        q.tick(w.at(t0));
        EQ(q.summary().quotes, 1);
        const std::string t = w.ticker(48800);
        q.trade(buy_yes(t, 800, 500, t0 + 500));    // before it went live: placing takes L
        q.trade(buy_yes(t, 800, 500, t0 + 1500, false));  // the taker sold YES: it took bids, not us
        q.trade(buy_yes(t, 700, 500, t0 + 1500));   // below our price
        q.trade(buy_yes("KXBTCD-OTHER", 800, 500, t0 + 1500));
        CHECK(q.summary().fill_ms < 0);
        q.trade(buy_yes(t, 800, 500, t0 + 1600));
        EQ(q.summary().fill_ms, t0 + 1600);
        EQ(q.orders().size(), size_t(1));
        EQ(q.trades().size(), size_t(1));
    });

    test("strict: behind the queue we joined; a trade above our price fills at once", [&] {
        World w = good();
        const std::string t = w.ticker(48800);
        ShadowQuoter q(FillModel::strict, set, kSettles);
        q.tick(w.at(t0));
        q.trade(buy_yes(t, 800, 6000, t0 + 1500));
        CHECK(q.summary().fill_ms < 0);
        q.trade(buy_yes(t, 800, 4000, t0 + 1700));  // exactly the 100 ahead of us: still not us
        CHECK(q.summary().fill_ms < 0);
        q.trade(buy_yes(t, 800, 1, t0 + 1800));
        EQ(q.summary().fill_ms, t0 + 1800);
        EQ(q.trades().size(), size_t(3));
        CHECK(q.trades().back().filled && !q.trades().front().filled);

        ShadowQuoter through(FillModel::strict, set, kSettles);
        through.tick(w.at(t0));
        through.trade(buy_yes(t, 900, 100, t0 + 1500));
        EQ(through.summary().fill_ms, t0 + 1500);
        EQ(through.orders()[0].trades_through, 1);
    });

    test("a cancel takes L to land: trades in flight still fill, later ones don't", [&] {
        for (bool late : {false, true}) {
            World w = good();
            const std::string t = w.ticker(48800);
            ShadowQuoter q(FillModel::generous, set, kSettles);
            q.tick(w.at(t0));
            w.p(48800, 0.08);  // p1 rises past the ask: cancel
            q.tick(w.at(t0 + 2000));
            q.trade(buy_yes(t, 800, 100, late ? t0 + 3000 : t0 + 2999));
            q.tick(w.at(t0 + 4000));
            if (late) {
                CHECK(q.summary().fill_ms < 0);
                EQ(q.orders().size(), size_t(1));
                EQ(q.orders()[0].cancel_reason, std::string("margin"));
                EQ(q.orders()[0].dead_ms, t0 + 3000);
            } else {
                EQ(q.summary().fill_ms, t0 + 2999);
                EQ(q.orders()[0].cancel_reason, std::string("margin"));
            }
        }
    });

    test("a new order waits until the cancel has landed and late trades have arrived", [&] {
        World w = good();
        ShadowQuoter q(FillModel::generous, set, kSettles);
        q.tick(w.at(t0));
        w.ask(48800, 700);  // outbid; 7 cents is still 3 cents over p1
        q.tick(w.at(t0 + 1000));  // cancel decided; lands at t0 + 2000
        q.tick(w.at(t0 + 2400));  // late trades could still arrive until t0 + 2500
        EQ(q.summary().quotes, 1);
        q.tick(w.at(t0 + 2600));
        EQ(q.summary().quotes, 2);
        EQ(q.orders().size(), size_t(1));
        EQ(q.orders()[0].cancel_reason, std::string("outbid"));
        q.finish({});
        EQ(q.orders().size(), size_t(2));
        EQ(q.orders()[1].price_e4, int64_t(700));
    });

    test("after a fill: no more quotes; markouts at 10, 60 and 300 seconds; Kalshi's result", [&] {
        World w = good();
        const std::string t = w.ticker(48800);
        ShadowQuoter q(FillModel::generous, set, kSettles);
        q.tick(w.at(t0));
        w.p(48800, 0.045);
        w.center = 48510;
        q.tick(w.at(t0 + 1800));  // the last decision before the fill
        q.trade(buy_yes(t, 800, 100, t0 + 1900));
        w.p(48800, 0.05);
        q.tick(w.at(t0 + 2000));
        w.p(48800, 0.06);
        q.tick(w.at(t0 + 1900 + 9999));
        q.tick(w.at(t0 + 1900 + 10'000));
        w.p(48800, 0.07);
        q.tick(w.at(t0 + 1900 + 60'000));
        w.p(48800, 0.02);
        q.tick(w.at(t0 + 1900 + 300'000));
        EQ(q.summary().quotes, 1);  // the book still qualifies, but the event is done
        q.trade(buy_yes(t, 800, 100, t0 + 400'000));
        EQ(q.trades().size(), size_t(1));
        q.finish({{t, false}});
        const ShadowOrder& o = q.orders()[0];
        NEAR(o.before_fill.p1, 0.045, 1e-12);
        NEAR(o.before_fill.center, 48510, 1e-9);
        NEAR(o.after_fill.p1, 0.05, 1e-12);
        NEAR(o.after[0].p1, 0.06, 1e-12);
        NEAR(o.after[1].p1, 0.07, 1e-12);
        NEAR(o.after[2].p1, 0.02, 1e-12);
        EQ(o.result, 0);
        ShadowQuoter unknown(FillModel::generous, set, kSettles);
        unknown.tick(w.at(t0));
        unknown.finish({});
        EQ(unknown.orders()[0].result, -1);
    });

    test("summary: decisions in the window, allowed, with a candidate, and why not", [&] {
        World w = good();
        w.p(48800, 0.075);  // under the margin: allowed but nothing qualifies
        ShadowQuoter q(FillModel::strict, set, kSettles);
        q.tick(w.at(t0));
        w.p(48800, 0.04);
        q.tick(w.at(t0 + 200));
        w.status = "off";
        w.why = "no index";
        q.tick(w.at(t0 + 400));
        q.tick(w.at(kSettles - 600'000));
        const EventSummary& e = q.summary();
        EQ(e.event, kEvent);
        EQ(e.ticks_window, 4);
        EQ(e.ticks_open, 2);
        EQ(e.ticks_candidate, 1);
        EQ(e.blocked.at("no index"), 1);
        EQ(e.blocked.at("cutoff"), 1);
        EQ(e.quotes, 1);  // placed at the second decision, canceled at the third
        EQ(q.orders().size(), size_t(1));
        if (!q.orders().empty()) EQ(q.orders()[0].cancel_reason, std::string("data"));
        // A snapshot of another hour is ignored.
        Snapshot other = w.at(t0 + 600);
        other.settles_ms += 3'600'000;
        q.tick(other);
        EQ(q.summary().ticks_window, 4);
    });

    test("CSV rows have the headers' columns", [&] {
        World w = good();
        ShadowQuoter q(FillModel::strict, set, kSettles);
        q.tick(w.at(t0));
        q.trade(buy_yes(w.ticker(48800), 800, 50, t0 + 1500));
        q.trade(buy_yes(w.ticker(48800), 900, 50, t0 + 1600));
        for (int i = 1; i <= 1500; ++i) q.tick(w.at(t0 + 1600 + i * 200));
        q.finish({{w.ticker(48800), true}});
        const std::string orders = order_rows(q), trades = trade_rows(q), events = event_row(q);
        EQ(columns(orders.substr(0, orders.find('\n'))), columns(kOrdersHeader));
        EQ(columns(trades.substr(0, trades.find('\n'))), columns(kTradesHeader));
        EQ(columns(events.substr(0, events.find('\n'))), columns(kEventsHeader));
        EQ(std::count(trades.begin(), trades.end(), '\n'), 2L);
        CHECK(orders.find(",8.00,100.00,0.04,") != std::string::npos);  // price, queue ahead, p1
        CHECK(orders.substr(orders.size() - 3) == ",1\n");           // YES won
    });
}

int main() {
    rule_tests();
    shadow_tests();
    std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
