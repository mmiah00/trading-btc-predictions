// Tests for the engine's pricing and model tape, which need no network: build/pricing_tests
#include "kalshi_book.hpp"
#include "params_log.hpp"
#include "pricer.hpp"
#include "tail.hpp"
#include "tape.hpp"
#include <pricing_core/pricing.hpp>
#include <simdjson.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>
#include <unistd.h>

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

namespace fs = std::filesystem;
constexpr int64_t kHour20 = 1798401600000;   // 2026-12-27 20:00 UTC
constexpr int64_t kClose = kHour20 + 3'600'000;
const std::string kEvent = "KXBTCD-26DEC2716";  // settles 21:00 UTC (4 p.m. New York)

// ---- Lines as the recorder writes them ----

static std::string market_json(const std::string& event, double strike, const std::string& close, const char* type = "greater") {
    char k[32];
    std::snprintf(k, sizeof k, "%.2f", strike);
    return std::string("{\"ticker\":\"") + event + "-T" + k + "\",\"event_ticker\":\"" + event + "\",\"status\":\"active\"," +
           "\"strike_type\":\"" + type + "\",\"floor_strike\":" + k + ",\"open_time\":\"2026-12-27T20:00:00Z\",\"close_time\":\"" + close + "\"}";
}
static std::string list_line(const std::vector<std::string>& markets) {
    std::string s = "{\"r\":1,\"c\":0,\"d\":{\"markets\":[";
    for (size_t i = 0; i < markets.size(); ++i) s += (i ? "," : "") + markets[i];
    return s + "],\"cursor\":\"\"}}";
}
using Levels = std::vector<std::pair<const char*, const char*>>;
static std::string side(const char* name, const Levels& l) {
    std::string s = std::string(",\"") + name + "\":[";
    for (size_t i = 0; i < l.size(); ++i) s += std::string(i ? "," : "") + "[\"" + l[i].first + "\",\"" + l[i].second + "\"]";
    return s + "]";
}
static std::string snap(int64_t conn, int64_t seq, const std::string& ticker, int64_t clock, const Levels& yes, const Levels& no) {
    return "{\"r\":" + std::to_string(kHour20 * 1'000'000 + seq) + ",\"c\":" + std::to_string(conn) +
           ",\"d\":{\"type\":\"orderbook_snapshot\",\"sid\":1,\"seq\":" + std::to_string(seq) + ",\"msg\":{\"market_ticker\":\"" + ticker +
           "\",\"market_id\":\"x\",\"clock\":" + std::to_string(clock) + (yes.empty() ? "" : side("yes_dollars_fp", yes)) +
           (no.empty() ? "" : side("no_dollars_fp", no)) + "}}}";
}
static std::string delta(int64_t conn, int64_t seq, const std::string& ticker, int64_t clock, const char* price, const char* d, const char* s) {
    return "{\"r\":" + std::to_string(kHour20 * 1'000'000 + seq) + ",\"c\":" + std::to_string(conn) +
           ",\"d\":{\"type\":\"orderbook_delta\",\"sid\":1,\"seq\":" + std::to_string(seq) + ",\"msg\":{\"market_ticker\":\"" + ticker +
           "\",\"market_id\":\"x\",\"clock\":" + std::to_string(clock) + ",\"price_dollars\":\"" + price + "\",\"delta_fp\":\"" + d +
           "\",\"side\":\"" + s + "\",\"ts_ms\":1}}}";
}
static std::string index5_line(int64_t recv_ms, double value) {
    char v[32];
    std::snprintf(v, sizeof v, "%.2f", value);
    return "{\"r\":" + std::to_string(recv_ms * 1'000'000) + R"(,"c":1,"d":{"type":"cfbenchmarks_value_5hz","sid":2,"msg":{"index_id":"BRTI","value_usd":")" + v + "\"}}}";
}
static std::string print_line(int64_t time_ms, double value) {
    char v[32];
    std::snprintf(v, sizeof v, "%.2f", value);
    return "{\"r\":" + std::to_string((time_ms + 30) * 1'000'000) +
           R"(,"c":1,"d":{"type":"cfbenchmarks_value","sid":1,"msg":{"index_id":"BRTI","data":"{\"type\":\"value\",\"time\":)" +
           std::to_string(time_ms) + R"(,\"id\":\"BRTI\",\"value\":\")" + v + R"(\"}"}}})";
}

static Params params(int64_t made, int64_t close, double tau_s, double variance, double scale, double nu, const char* status = "ok") {
    Params p;
    p.made_ms = made;
    p.close_ms = close;
    p.tau_s = tau_s;
    p.variance = variance;
    p.scale = scale;
    p.nu = nu;
    p.version = "6";
    p.status = status;
    return p;
}

static const std::string T1 = kEvent + "-T50099.99", T2 = kEvent + "-T50199.99";

static void book_tests() {
    test("the market list gives each event's strikes, low to high; only 'greater' markets", [] {
        KalshiBooks b;
        b.market_list(list_line({market_json(kEvent, 50199.99, "2026-12-27T21:00:00Z"), market_json(kEvent, 50099.99, "2026-12-27T21:00:00Z"),
                                 market_json("KXBTCD-26DEC2717", 50099.99, "2026-12-27T22:00:00Z"),
                                 market_json(kEvent, 1, "2026-12-27T21:00:00Z", "between"), market_json(kEvent, 2, "not a time")}));
        auto m = b.event_markets(kClose);
        EQ(m.size(), size_t(2));
        EQ(m[0]->ticker, T1);
        EQ(m[1]->strike, 50199.99);
        EQ(m[0]->event, kEvent);
        EQ(m[0]->open_ms, kHour20);
        EQ(b.event_markets(kClose + 3'600'000).size(), size_t(1));
        EQ(b.markets(), size_t(3));
        b.market_list("not json");
        EQ(b.markets(), size_t(3));
    });

    test("a snapshot gives the best YES bid, and the YES ask is 1 minus the best NO bid", [] {
        KalshiBooks b;
        CHECK(!b.quote(T1));
        b.book(snap(7, 1, T1, 100, {{"0.0900", "3.00"}, {"0.1000", "5.00"}}, {{"0.8700", "1.00"}, {"0.8800", "4.00"}}));
        auto q = b.quote(T1);
        CHECK(q.has_value());
        EQ(q->bid_e4, int64_t(1000));
        EQ(q->bid_size_e2, int64_t(500));
        EQ(q->ask_e4, int64_t(1200));
        EQ(q->ask_size_e2, int64_t(400));
        EQ(b.last_recv_ns(), kHour20 * 1'000'000 + 1);
    });

    test("changes apply; those the snapshot already includes are skipped", [] {
        KalshiBooks b;
        b.book(snap(7, 1, T1, 100, {{"0.1000", "5.00"}, {"0.0900", "3.00"}}, {{"0.8800", "4.00"}}));
        b.book(delta(7, 2, T1, 100, "0.1100", "2.00", "yes"));   // same clock as the snapshot: already in it
        EQ(b.quote(T1)->bid_e4, int64_t(1000));
        b.book(delta(7, 3, T1, 101, "0.8900", "2.00", "no"));
        EQ(b.quote(T1)->ask_e4, int64_t(1100));
        EQ(b.quote(T1)->ask_size_e2, int64_t(200));
        b.book(delta(7, 4, T1, 101, "0.1000", "-5.00", "yes"));  // several changes can share one clock
        EQ(b.quote(T1)->bid_e4, int64_t(900));
        b.book(delta(7, 5, T1, 102, "0.0900", "-3.00", "yes"));
        EQ(b.quote(T1)->bid_e4, int64_t(-1));                     // empty side
        EQ(b.gaps(), uint64_t(0));
    });

    test("an empty snapshot is a trusted, empty book", [] {
        KalshiBooks b;
        b.book(snap(7, 1, T1, 100, {}, {}));
        auto q = b.quote(T1);
        CHECK(q.has_value());
        EQ(q->bid_e4, int64_t(-1));
        EQ(q->ask_e4, int64_t(-1));
    });

    test("a new connection, a lost message or an impossible change: untrusted until the next snapshot", [] {
        KalshiBooks b;
        b.book(snap(7, 1, T1, 100, {{"0.1000", "5.00"}}, {{"0.8800", "4.00"}}));
        b.book(snap(7, 2, T2, 100, {{"0.0500", "5.00"}}, {{"0.9400", "4.00"}}));
        b.book(delta(7, 4, T1, 101, "0.1000", "1.00", "yes"));  // seq 3 never came
        CHECK(!b.quote(T1));
        CHECK(!b.quote(T2));
        EQ(b.gaps(), uint64_t(1));
        b.book(snap(7, 5, T1, 102, {{"0.1000", "6.00"}}, {}));
        CHECK(b.quote(T1).has_value());
        CHECK(!b.quote(T2));
        b.book(delta(7, 6, T1, 103, "0.1000", "-7.00", "yes"));  // below zero: the book is wrong
        CHECK(!b.quote(T1));
        EQ(b.gaps(), uint64_t(2));
        b.book(snap(7, 7, T1, 104, {{"0.1000", "6.00"}}, {}));
        b.book(delta(8, 1, T1, 105, "0.1000", "1.00", "yes"));  // a new connection, before its snapshots
        CHECK(!b.quote(T1));
        b.book(snap(8, 2, T1, 50, {{"0.1200", "1.00"}}, {}));   // clocks start again on a new connection
        EQ(b.quote(T1)->bid_e4, int64_t(1200));
    });

    test("from the recorder's files, a jump in numbering is an acknowledgment; the recorder's gap events count", [] {
        KalshiBooks b(false);
        b.book(snap(7, 1, T1, 100, {{"0.1000", "5.00"}}, {{"0.8800", "4.00"}}));
        b.book(snap(7, 3, T2, 100, {{"0.0500", "5.00"}}, {}));   // seq 2 was Kalshi's "ok" when markets were added
        CHECK(b.quote(T1).has_value());
        CHECK(b.quote(T2).has_value());
        EQ(b.jumps(), uint64_t(1));
        EQ(b.gaps(), uint64_t(0));
        b.lost();                                              // the recorder reported lost messages
        CHECK(!b.quote(T1));
        CHECK(!b.quote(T2));
        EQ(b.gaps(), uint64_t(1));
        b.book(snap(7, 4, T1, 101, {{"0.1100", "1.00"}}, {}));  // the snapshot it asked for
        EQ(b.quote(T1)->bid_e4, int64_t(1100));
    });

    test("the recorder's events: only order book gaps on Kalshi's market feed", [] {
        CHECK(recorder_book_gap(R"({"r":1,"c":5,"d":{"kind":"gap","feed":"kalshi_markets","detail":{"channel":"orderbook_delta","expected":10,"got":12}}})"));
        CHECK(!recorder_book_gap(R"({"r":1,"c":5,"d":{"kind":"gap","feed":"kalshi_markets","detail":{"channel":"ticker","expected":10,"got":12}}})"));
        CHECK(!recorder_book_gap(R"({"r":1,"c":5,"d":{"kind":"gap","feed":"kalshi_index","detail":{"channel":"orderbook_delta"}}})"));
        CHECK(!recorder_book_gap(R"({"r":1,"c":5,"d":{"kind":"ok","feed":"kalshi_markets","detail":""}})"));
        CHECK(!recorder_book_gap(R"({"r":1,"c":0,"d":{"kind":"rest_rtt_ns","feed":"kalshi_rest","detail":48202909}})"));
        CHECK(!recorder_book_gap("not json"));
    });
}

// Three strikes listed with trusted books; the index stays at `center`. price() feeds the index up to the moment
// priced, as the engine's catch-up does, so times must not go backwards within one Setup.
struct Setup {
    Market market;
    KalshiBooks books;
    double center;
    explicit Setup(double c = 50150.0) : center(c) {
        books.market_list(list_line({market_json(kEvent, 50099.99, "2026-12-27T21:00:00Z"), market_json(kEvent, 50199.99, "2026-12-27T21:00:00Z"),
                                     market_json(kEvent, 60000, "2026-12-27T21:00:00Z")}));
        books.book(snap(7, 1, T1, 100, {{"0.6000", "5.00"}}, {{"0.3800", "4.00"}}));
        books.book(snap(7, 2, T2, 100, {{"0.3500", "2.00"}}, {{"0.6300", "1.00"}}));
        books.book(snap(7, 3, kEvent + "-T60000.00", 100, {{"0.0100", "900.00"}}, {{"0.0100", "900.00"}}));
    }
    Snapshot at(int64_t t, const Params* p) {
        market.index5(t * 1'000'000, index5_line(t, center));
        return price(t, market, books, p);
    }
};

static void pricer_tests() {
    const int64_t made = kHour20 + 30 * 60'000 + 25'000;   // R's run at 20:30:25 ...
    const double var = 2.118e-5, scale = 1.0089, nu = 3.45;
    const Params p = params(made, kClose, 29 * 60, var, scale, nu);  // ... covering the 29 minutes after its last candle

    test("at R's moment p1 is paper trading's: shape_cdf((center - K) / (center x sqrt(variance) x scale), nu)", [&] {
        Setup s;
        const int64_t at = kClose - 29 * 60'000;  // 20:31:00
        Snapshot snap = s.at(at, &p);
        EQ(snap.status, std::string("ok"));
        EQ(snap.why, std::string(""));
        EQ(snap.event, kEvent);
        CHECK(snap.dist.has_value());
        const double width = 50150.0 * std::sqrt(var) * scale;
        NEAR(snap.dist->width, width, 1e-6);
        NEAR(snap.dist->mean, 50150.0, 1e-9);
        EQ(snap.strikes.size(), size_t(3));
        NEAR(snap.strikes[0].p1, pricing::shape_cdf((50150.0 - 50099.99) / width, nu), 1e-12);
        NEAR(snap.strikes[1].p1, pricing::shape_cdf((50150.0 - 50199.99) / width, nu), 1e-12);
        CHECK(snap.strikes[0].p1 > 0.5 && snap.strikes[1].p1 < 0.5);
        EQ(snap.books_trusted, 3);
        EQ(snap.strikes[0].quote->ask_e4, int64_t(6200));
        EQ(snap.center_age_ms, int64_t(0));
    });

    test("p1 never uses Kalshi's prices", [&] {
        Setup a, b;
        b.books.book(delta(7, 4, T1, 101, "0.9000", "50.00", "yes"));  // someone bids 90¢ for YES
        const int64_t at = kClose - 20 * 60'000;
        EQ(a.at(at, &p).strikes[0].p1, b.at(at, &p).strikes[0].p1);
        EQ(b.at(at, &p).strikes[0].quote->bid_e4, int64_t(9000));
    });

    test("with time passing, the width narrows and the probabilities move away from a half", [&] {
        Setup s;
        auto early = s.at(kClose - 29 * 60'000, &p), late = s.at(kClose - 25 * 60'000, &p);
        CHECK(late.dist->width < early.dist->width);
        CHECK(late.strikes[0].p1 > early.strikes[0].p1);
        CHECK(late.strikes[1].p1 < early.strikes[1].p1);
    });

    test("in the final minute the prints already in count; at the last second the outcome is nearly known", [&] {
        Setup s(50150.0);
        // Prints 50 dollars above the strike for the window so far, the index there too.
        for (int64_t t = kClose - 60'000; t <= kClose - 2000; t += 1000) s.market.index1((t + 30) * 1'000'000, print_line(t, 50150.0));
        const Params late = params(kClose - 5 * 60'000 + 25'000, kClose, 5 * 60, var, scale, nu);
        auto snap = s.at(kClose - 1000, &late);
        EQ(snap.status, std::string("settling"));
        EQ(snap.why, std::string("final minute"));
        EQ(snap.prints.second, 59);
        CHECK(snap.strikes[0].p1 > 0.999999);
        CHECK(snap.strikes[1].p1 < 1e-6);
    });

    test("off without a forecast, with an old one, with one for a later hour, or with no fresh index", [&] {
        Setup s;
        const int64_t at = kClose - 20 * 60'000;  // 20:40
        EQ(s.at(made - 1000, &p).why, std::string("forecast made later"));
        auto none = s.at(at, nullptr);
        EQ(none.status, std::string("off"));
        EQ(none.why, std::string("no forecast"));
        CHECK(!none.dist);
        CHECK(std::isnan(none.strikes[0].p1));
        EQ(none.strikes.size(), size_t(3));  // the quotes are still there to log
        const Params later = params(made, kClose + 3'600'000, 29 * 60, var, scale, nu);
        EQ(s.at(at, &later).why, std::string("forecast for a later hour"));
        auto old = s.at(made + 11 * 60'000 + 1000, &p);
        EQ(old.why, std::string("forecast older than 11 minutes"));
        Market quiet;  // no index at all
        EQ(price(at, quiet, s.books, &p).why, std::string("no index"));
        Market stale;
        stale.index5((at - 11'000) * 1'000'000, index5_line(at - 11'000, 50150.0));
        auto st = price(at, stale, s.books, &p);
        EQ(st.why, std::string("index older than 10 s"));
        EQ(st.center_age_ms, int64_t(11'000));
        CHECK(!st.dist);
    });

    test("live from the feed, an index received just after the second counts as 0 ms old and is used", [&] {
        Setup s;
        const int64_t at = kClose - 20 * 60'000;
        Market fresh;
        fresh.index5((at + 117) * 1'000'000, index5_line(at + 117, 50150.0));
        auto f = price(at, fresh, s.books, &p);
        EQ(f.center_age_ms, int64_t(0));
        EQ(f.why, std::string(""));
        CHECK(f.dist && f.center && *f.center == 50150.0);
    });

    test("halted in a release hour; params from the hour before carry into the next until R's first run", [&] {
        Setup s;
        const Params rel = params(made, kClose, 29 * 60, var, scale, nu, "release");
        auto h = s.at(kClose - 20 * 60'000, &rel);
        EQ(h.status, std::string("halted"));
        EQ(h.why, std::string("release hour"));
        CHECK(h.dist.has_value());  // still priced, for the tape
        const Params last = params(kClose - 5 * 60'000 + 25'000, kClose, 5 * 60, var, scale, nu);
        auto next = s.at(kClose + 20'000, &last);  // 21:00:20, before R's 21:00:25 run
        EQ(next.why, std::string("no markets for this hour"));  // nothing listed for 22:00 in this setup
        CHECK(next.dist.has_value());
    });

    test("only strikes still open go on the tape", [&] {
        Setup s;
        auto snap = s.at(kClose - 20 * 60'000, &p);
        CHECK(worth_logging(snap.strikes[0]));
        CHECK(!worth_logging(snap.strikes[2]));  // $60,000: p1 is zero and both quotes are at 1¢ and 99¢
        StrikeValue far = snap.strikes[2];
        far.quote->bid_e4 = 300;                 // but if the market still bids 3¢, it is kept
        CHECK(worth_logging(far));
        far.quote.reset();
        CHECK(!worth_logging(far));
    });
}

static std::string temp_dir() {
    char dir[] = "/tmp/engine_tape_XXXXXX";
    CHECK(mkdtemp(dir));
    return dir;
}

static void tape_tests() {
    test("a tape line is one JSON object with what the engine believed", [] {
        Setup s;
        const Params p = params(kHour20 + 30 * 60'000 + 25'000, kClose, 29 * 60, 2.118e-5, 1.0089, 3.45);
        const auto snap = s.at(kClose - 29 * 60'000, &p);
        const std::string line = tape_line(snap, 123);
        simdjson::dom::parser parser;
        simdjson::dom::element doc;
        CHECK(!parser.parse(line).get(doc));
        int64_t r = 0, t = 0;
        CHECK(!doc["r"].get_int64().get(r) && r == 123);
        CHECK(!doc["d"]["t"].get_int64().get(t) && t == kClose - 29 * 60'000);
        std::string_view status, event, version;
        CHECK(!doc["d"]["status"].get_string().get(status) && status == "ok");
        CHECK(!doc["d"]["event"].get_string().get(event) && event == kEvent);
        CHECK(!doc["d"]["model"]["version"].get_string().get(version) && version == "6");
        simdjson::dom::array strikes;
        CHECK(!doc["d"]["strikes"].get_array().get(strikes));
        EQ(strikes.size(), size_t(2));  // the $60,000 strike is left out
        double p1 = 0, ask = 0, width = 0;
        CHECK(!strikes.at(0)["p1"].get_double().get(p1));
        NEAR(p1, snap.strikes[0].p1, 1e-6);
        CHECK(!strikes.at(0)["ask"].get_double().get(ask) && ask == 0.62);
        CHECK(!doc["d"]["width"].get_double().get(width));
        NEAR(width, snap.dist->width, 0.005);
        const auto off = tape_line(s.at(kClose - 29 * 60'000, nullptr), 1);
        CHECK(!parser.parse(off).get(doc));
        CHECK(doc["d"]["model"].is_null() && doc["d"]["width"].is_null());
        CHECK(off.find("\"p1\":null") != std::string::npos);
    });

    test("the tape writer makes hourly files that the recorder's readers can follow", [] {
        const std::string dir = temp_dir();
        const int64_t t0 = (kHour20 - 2000) * 1'000'000;  // 19:59:58
        {
            TapeWriter w(dir);
            for (int i = 0; i < 5; ++i) {
                const int64_t ns = t0 + i * 1'000'000'000LL;
                w.write(ns, "{\"r\":" + std::to_string(ns) + ",\"c\":0,\"d\":{\"i\":" + std::to_string(i) + "}}");
                w.tick(ns);
            }
            EQ(w.lines(), uint64_t(5));
            CHECK(fs::exists(w.current_file() + ".part"));  // still being written
        }
        StreamTail tail(dir, "engine_tape");
        const auto files = tail.files();
        EQ(files.size(), size_t(2));  // 19:59:58 and 20:00:00
        CHECK(files[0].find("engine_tape_20261227T195958Z.jsonl.zst") != std::string::npos);
        CHECK(files[1].find("engine_tape_20261227T200000Z.jsonl.zst") != std::string::npos);
        tail.start_at(kHour20 - 10'000);
        std::vector<int64_t> got;
        tail.poll(INT64_MAX, [&](int64_t r, std::string_view) { got.push_back(r); });
        EQ(got.size(), size_t(5));
        EQ(got.front(), t0);
        EQ(got.back(), t0 + 4'000'000'000LL);
        fs::remove_all(dir);
    });

    test("a file left by a crash is marked and stays readable", [] {
        const std::string dir = temp_dir();
        const int64_t ns = kHour20 * 1'000'000;
        std::string part, kept = dir + "/flushed_copy";
        {
            TapeWriter w(dir);
            w.write(ns, "{\"r\":" + std::to_string(ns) + ",\"c\":0,\"d\":{}}");
            w.tick(ns + 6'000'000'000LL);  // flushed, frame not ended: what a crash would leave
            part = w.current_file() + ".part";
            fs::copy_file(part, kept);
            const std::string final_path = w.current_file();
            w.finish();
            fs::remove(final_path);
        }
        fs::rename(kept, part);         // as if the writer had died here
        TapeWriter again(dir);
        CHECK(!fs::exists(part));
        CHECK(fs::exists(dir + "/engine_tape/2026-12-27/engine_tape_20261227T200000Z.crashed.jsonl.zst"));
        StreamTail tail(dir, "engine_tape");
        tail.start_at(kHour20 - 1000);
        int n = 0;
        tail.poll(INT64_MAX, [&](int64_t, std::string_view) { ++n; });
        EQ(n, 1);
        fs::remove_all(dir);
    });
}

static void params_log_tests() {
    test("forecast_log.csv gives the forecast current at each moment", [] {
        const std::string dir = temp_dir(), path = dir + "/forecast_log.csv";
        {
            std::ofstream f(path);
            f << "\"made\",\"event\",\"close\",\"left\",\"center\",\"center_source\",\"variance\",\"scale\",\"nu\",\"version\",\"release\"\n"
              << "1798403125,\"KXBTCD-26DEC2716\",1798405200,34,50100.5,\"relay\",1.2e-05,1,5,\"6\",\"\"\n"
              << "1798402825,\"KXBTCD-26DEC2716\",1798405200,39,50090.25,\"relay\",1.4e-05,1.02,4.5,\"6\",\"CPI\"\n";
        }
        ParamsLog log;
        std::string error;
        CHECK(log.load(path, error));
        EQ(log.size(), size_t(2));
        CHECK(log.at(1798402825000 - 1) == nullptr);
        const Params* a = log.at(1798402825000 + 60'000);
        CHECK(a && a->tau_s == 39 * 60 && a->variance == 1.4e-05 && a->scale == 1.02 && a->nu == 4.5 && a->status == "release");
        const Params* b = log.at(1798403125000);
        CHECK(b && b->tau_s == 34 * 60 && b->status == "ok" && b->version == "6" && b->close_ms == 1798405200000);
        { std::ofstream(path, std::ios::app) << "1798403425,\"x\",1798405200,29,1,\"relay\",not,1,5,\"6\",\"\"\n"; }
        CHECK(!log.load(path, error));
        CHECK(error.find("row 4") != std::string::npos);
        CHECK(!log.load(dir + "/missing.csv", error));
        fs::remove_all(dir);
    });

    test("CSV fields: quotes, commas inside quotes, doubled quotes, empty fields", [] {
        auto f = csv_fields("1,\"a,b\",\"say \"\"hi\"\"\",,\"\"\r");
        EQ(f.size(), size_t(5));
        EQ(f[1], std::string("a,b"));
        EQ(f[2], std::string("say \"hi\""));
        EQ(f[3], std::string(""));
        EQ(f[4], std::string(""));
    });
}

int main() {
    book_tests();
    pricer_tests();
    tape_tests();
    params_log_tests();
    std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
