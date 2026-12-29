// Tests for the engine's own order book and index feed, without the network, on messages in the formats the recorder
// has stored from Kalshi (data/raw/kalshi_book, kalshi_index*, kalshi_rest_book, December 27, 2026):
// build/market_feed_tests
#include "market_feed_state.hpp"
#include <cstdio>
#include <functional>
#include <string>

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define EQ(a, b) do { ++checks; auto va = (a); auto vb = (b); if (!(va == vb)) { ++failures; \
    std::printf("  FAILED %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)
static void test(const char* name, const std::function<void()>& f) {
    int before = failures;
    f();
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}
static bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// December 27, 2026, 20:00 UTC (in ns), with the 21:00 event open.
constexpr int64_t kT0 = 1798401600LL * 1'000'000'000;
constexpr int64_t kSec = 1'000'000'000;
const std::string kEvent = "KXBTCD-26DEC2716";

static std::string ticker(double strike) {
    char k[32];
    std::snprintf(k, sizeof k, "%s-T%.2f", kEvent.c_str(), strike);
    return k;
}
static std::string market_json(double strike, const char* close = "2026-12-27T21:00:00Z", const char* type = "greater") {
    char k[32];
    std::snprintf(k, sizeof k, "%.2f", strike);
    return "{\"ticker\":\"" + ticker(strike) + "\",\"event_ticker\":\"" + kEvent + "\",\"status\":\"active\",\"strike_type\":\"" + type +
           "\",\"floor_strike\":" + k + ",\"open_time\":\"2026-12-27T20:00:00Z\",\"close_time\":\"" + close + "\"}";
}
static std::string rest_list(const std::vector<std::string>& markets) {
    std::string s = "{\"markets\":[";
    for (size_t i = 0; i < markets.size(); ++i) s += (i ? "," : "") + markets[i];
    return s + "],\"cursor\":\"\"}";
}
using Levels = std::vector<std::pair<const char*, const char*>>;
static std::string side(const char* name, const Levels& l) {
    std::string s = std::string(",\"") + name + "\":[";
    for (size_t i = 0; i < l.size(); ++i) s += std::string(i ? "," : "") + "[\"" + l[i].first + "\",\"" + l[i].second + "\"]";
    return s + "]";
}
static std::string subscribed(const char* channel, int sid) {
    return "{\"type\":\"subscribed\",\"id\":1,\"msg\":{\"channel\":\"" + std::string(channel) + "\",\"sid\":" + std::to_string(sid) + "}}";
}
static std::string ok(int sid, int seq) {
    return "{\"id\":9,\"type\":\"ok\",\"sid\":" + std::to_string(sid) + ",\"seq\":" + std::to_string(seq) + ",\"msg\":[\"" + ticker(50100) + "\"]}";
}
static std::string snap(int seq, double strike, int64_t clock, const Levels& yes, const Levels& no, int sid = 1) {
    return "{\"type\":\"orderbook_snapshot\",\"sid\":" + std::to_string(sid) + ",\"seq\":" + std::to_string(seq) +
           ",\"msg\":{\"market_ticker\":\"" + ticker(strike) + "\",\"market_id\":\"x\",\"clock\":" + std::to_string(clock) +
           (yes.empty() ? "" : side("yes_dollars_fp", yes)) + (no.empty() ? "" : side("no_dollars_fp", no)) + "},\"sending_ts_ms\":1}";
}
static std::string delta(int seq, double strike, int64_t clock, const char* price, const char* d, const char* s, int sid = 1) {
    return "{\"type\":\"orderbook_delta\",\"sid\":" + std::to_string(sid) + ",\"seq\":" + std::to_string(seq) +
           ",\"msg\":{\"market_ticker\":\"" + ticker(strike) + "\",\"market_id\":\"x\",\"clock\":" + std::to_string(clock) +
           ",\"price_dollars\":\"" + price + "\",\"delta_fp\":\"" + d + "\",\"side\":\"" + s + "\",\"ts_ms\":1},\"sending_ts_ms\":1}";
}
static std::string index5(int seq, const char* value) {
    return "{\"type\":\"cfbenchmarks_value_5hz\",\"sid\":2,\"seq\":" + std::to_string(seq) + ",\"msg\":{\"index_id\":\"BRTI\",\"value_usd\":\"" +
           value + "\",\"source_ts_ms\":1}}";
}
static std::string index1(int seq, int64_t time_ms, const char* value) {
    return "{\"type\":\"cfbenchmarks_value\",\"sid\":3,\"seq\":" + std::to_string(seq) +
           R"(,"msg":{"index_id":"BRTI","data":"{\"type\":\"value\",\"time\":)" + std::to_string(time_ms) + R"(,\"id\":\"BRTI\",\"value\":\")" +
           value + R"(\"}"}})";
}

// A feed connected, subscribed to the two lowest markets, with their snapshots in: seq 1 and 2 on sid 1.
static MarketFeedState ready_feed() {
    MarketFeedState f;
    f.set_markets(rest_list({market_json(50000), market_json(50100)}), kT0);
    f.on_connected(1, kT0);
    f.on_message(kT0 + 1, subscribed("cfbenchmarks_value_5hz", 2));
    f.on_message(kT0 + 2, subscribed("cfbenchmarks_value", 3));
    f.on_message(kT0 + 3, subscribed("orderbook_delta", 1));
    f.on_message(kT0 + 4, snap(1, 50000, 10, {{"0.4000", "5.00"}}, {{"0.5500", "7.00"}}));
    f.on_message(kT0 + 5, snap(2, 50100, 11, {{"0.3000", "2.00"}}, {}));
    return f;
}

int main() {
    test("on connecting: the index subscriptions, then the order books of the wanted markets", [] {
        MarketFeedState f;
        CHECK(f.set_markets(rest_list({market_json(50000), market_json(50100)}), kT0).empty());   // not connected yet
        EQ(f.wanted().size(), size_t(2));
        auto cmds = f.on_connected(1, kT0);
        EQ(cmds.size(), size_t(3));
        EQ(cmds[0], std::string(R"({"id":1,"cmd":"subscribe","params":{"channels":["cfbenchmarks_value"],"index_ids":["BRTI"]}})"));
        EQ(cmds[1], std::string(R"({"id":2,"cmd":"subscribe","params":{"channels":["cfbenchmarks_value_5hz"],"index_ids":["BRTI"]}})"));
        EQ(cmds[2], R"({"id":3,"cmd":"subscribe","params":{"channels":["orderbook_delta"],"market_tickers":[")" + ticker(50000) + "\",\"" +
                        ticker(50100) + "\"]}}");
        CHECK(!f.subscribed());
        CHECK(!f.all_trusted());
    });

    test("the market list: KXBTCD's markets still open, those the filter accepts; an unreadable list changes nothing", [] {
        MarketFeedState f;
        f.set_markets(rest_list({market_json(50000), market_json(50100), market_json(50200, "2026-12-27T19:00:00Z"),
                                 market_json(1, "2026-12-27T21:00:00Z", "between"), market_json(50300)}),
                      kT0, [](const MarketInfo& m) { return m.strike < 50250; });
        EQ(f.wanted(), (std::set<std::string>{ticker(50000), ticker(50100)}));
        f.take_notes();
        CHECK(f.set_markets("{\"error\":\"too many requests\"}", kT0).empty());
        EQ(f.wanted().size(), size_t(2));
        auto notes = f.take_notes();
        CHECK(notes.size() == 1 && has(notes[0], "unreadable"));
        // Without a filter, at the close: none still open.
        f.set_markets(rest_list({market_json(50000)}), kT0 + 3600 * kSec);
        CHECK(f.wanted().empty());
    });

    test("markets added before the acknowledgment wait for it, then join the subscription by its sid", [] {
        MarketFeedState f;
        f.set_markets(rest_list({market_json(50000)}), kT0);
        f.on_connected(1, kT0);
        CHECK(f.set_markets(rest_list({market_json(50000), market_json(50100)}), kT0 + kSec).empty());
        auto cmds = f.on_message(kT0 + 2 * kSec, subscribed("orderbook_delta", 7));
        EQ(cmds.size(), size_t(1));
        EQ(cmds[0], R"({"id":4,"cmd":"update_subscription","params":{"sid":7,"action":"add_markets","market_tickers":[")" +
                        ticker(50100) + "\"]}}");
        CHECK(f.subscribed());
        // Later additions go at once; markets already in are not sent again.
        cmds = f.set_markets(rest_list({market_json(50000), market_json(50100), market_json(50200)}), kT0 + 3 * kSec);
        EQ(cmds.size(), size_t(1));
        CHECK(has(cmds[0], "add_markets") && has(cmds[0], ticker(50200)) && !has(cmds[0], ticker(50100)));
        CHECK(f.set_markets(rest_list({market_json(50000), market_json(50100), market_json(50200)}), kT0 + 4 * kSec).empty());
    });

    test("snapshots and changes rebuild the books; all trusted once every wanted market has its snapshot", [] {
        MarketFeedState f = ready_feed();
        CHECK(f.all_trusted());
        EQ(f.trusted(), size_t(2));
        auto q = f.books().quote(ticker(50000));
        CHECK(q && q->bid_e4 == 4000 && q->ask_e4 == 4500 && q->bid_size_e2 == 500);
        CHECK(f.on_message(kT0 + 6, delta(3, 50000, 12, "0.4100", "3.00", "yes")).empty());
        q = f.books().quote(ticker(50000));
        CHECK(q && q->bid_e4 == 4100 && q->bid_size_e2 == 300);
        EQ(f.books().level(ticker(50000), true, 4000), std::optional<int64_t>(500));
        EQ(f.books().level(ticker(50000), false, 4000), std::optional<int64_t>(0));
        EQ(f.last_book_ns(), kT0 + 6);
        EQ(f.gaps(), uint64_t(0));
        EQ(f.messages(), uint64_t(6));
    });

    test("an acknowledgment's sequence number is not a gap", [] {
        MarketFeedState f = ready_feed();
        f.on_message(kT0 + 6, ok(1, 3));
        f.on_message(kT0 + 7, delta(4, 50000, 12, "0.4100", "3.00", "yes"));
        EQ(f.gaps(), uint64_t(0));
        CHECK(f.all_trusted());
    });

    test("a lost change: every book untrusted, snapshots asked for at once, trusted again as they arrive", [] {
        MarketFeedState f = ready_feed();
        f.take_notes();
        f.lose_next_book_message();
        CHECK(f.on_message(kT0 + 6, delta(3, 50000, 12, "0.4100", "3.00", "yes")).empty());
        EQ(f.messages(), uint64_t(5));   // dropped before counting, as if never received
        auto cmds = f.on_message(kT0 + 7, delta(4, 50100, 13, "0.3000", "1.00", "yes"));
        EQ(f.gaps(), uint64_t(1));
        EQ(f.trusted(), size_t(0));
        CHECK(!f.all_trusted());
        EQ(cmds.size(), size_t(1));
        EQ(cmds[0], R"({"id":4,"cmd":"update_subscription","params":{"sid":1,"action":"get_snapshot","market_tickers":[")" +
                        ticker(50000) + "\",\"" + ticker(50100) + "\"]}}");
        EQ(f.snapshot_requests(), uint64_t(1));
        auto notes = f.take_notes();
        CHECK(notes.size() == 3 && has(notes[1], "expected 3, got 4") && has(notes[2], "snapshots asked for 2"));
        f.on_message(kT0 + 8, ok(1, 5));
        f.on_message(kT0 + 9, snap(6, 50000, 20, {{"0.4100", "3.00"}}, {{"0.5500", "7.00"}}));
        EQ(f.trusted(), size_t(1));
        f.on_message(kT0 + 10, snap(7, 50100, 21, {{"0.3000", "3.00"}}, {}));
        CHECK(f.all_trusted());
        EQ(f.gaps(), uint64_t(1));
    });

    test("snapshot requests: at most one every 5 seconds; one that has to wait goes out with tick", [] {
        MarketFeedState f = ready_feed();
        f.lose_next_book_message();
        f.on_message(kT0 + kSec, delta(3, 50000, 12, "0.4100", "3.00", "yes"));
        EQ(f.on_message(kT0 + kSec, delta(4, 50000, 13, "0.4100", "1.00", "yes")).size(), size_t(1));
        f.on_message(kT0 + 2 * kSec, snap(5, 50000, 20, {{"0.4100", "3.00"}}, {}));
        f.on_message(kT0 + 2 * kSec, snap(6, 50100, 21, {{"0.3000", "3.00"}}, {}));
        CHECK(f.all_trusted());
        // A second loss 2 seconds after the request: nothing sent yet.
        f.lose_next_book_message();
        f.on_message(kT0 + 3 * kSec, delta(7, 50000, 22, "0.4100", "3.00", "yes"));
        CHECK(f.on_message(kT0 + 3 * kSec, delta(8, 50000, 23, "0.4100", "1.00", "yes")).empty());
        EQ(f.gaps(), uint64_t(2));
        CHECK(f.tick(kT0 + 5 * kSec).empty());
        auto cmds = f.tick(kT0 + 6 * kSec);
        EQ(cmds.size(), size_t(1));
        CHECK(has(cmds[0], "get_snapshot") && has(cmds[0], ticker(50000)) && has(cmds[0], ticker(50100)));
        EQ(f.snapshot_requests(), uint64_t(2));
        CHECK(f.tick(kT0 + 7 * kSec).empty());
    });

    test("a book still untrusted 5 seconds on is asked for again; one Kalshi just sent is not", [] {
        MarketFeedState f;
        f.set_markets(rest_list({market_json(50000), market_json(50100)}), kT0);
        f.on_connected(1, kT0);
        f.on_message(kT0 + 1, subscribed("orderbook_delta", 1));
        f.on_message(kT0 + 2, snap(1, 50000, 10, {{"0.4000", "5.00"}}, {}));
        CHECK(f.tick(kT0 + 4 * kSec).empty());
        auto cmds = f.tick(kT0 + 5 * kSec);
        EQ(cmds.size(), size_t(1));
        CHECK(has(cmds[0], "get_snapshot") && has(cmds[0], ticker(50100)) && !has(cmds[0], ticker(50000)));
        // A change that takes a level below zero: Kalshi's book and ours disagree, so that book is asked for again.
        f.on_message(kT0 + 6 * kSec, snap(2, 50100, 11, {{"0.3000", "2.00"}}, {}));
        f.on_message(kT0 + 6 * kSec, delta(3, 50000, 12, "0.4000", "-6.00", "yes"));
        EQ(f.trusted(), size_t(1));
        CHECK(f.tick(kT0 + 9 * kSec).empty());   // its last request was under 5 seconds ago
        cmds = f.tick(kT0 + 10 * kSec);
        CHECK(cmds.size() == 1 && has(cmds[0], ticker(50000)) && !has(cmds[0], ticker(50100)));
        EQ(f.gaps(), uint64_t(0));
    });

    test("a lost message in the index's subscription counts apart and asks for nothing", [] {
        MarketFeedState f = ready_feed();
        f.on_message(kT0 + 6, index5(10, "50120.50000000"));
        CHECK(f.on_message(kT0 + 7, index5(12, "50121.00000000")).empty());
        EQ(f.index_gaps(), uint64_t(1));
        EQ(f.gaps(), uint64_t(0));
        CHECK(f.all_trusted());
    });

    test("the relayed index: the 5 Hz value is the center, the 1-second prints count for the window", [] {
        MarketFeedState f = ready_feed();
        f.on_message(kT0 + 6, index5(1, "50120.50000000"));
        auto c = f.market().center(kT0 + 7, kSec);
        CHECK(c && *c == 50120.5);
        EQ(f.last_index_ns(), kT0 + 6);
        const int64_t t_ms = kT0 / 1'000'000 + 3600'000 - 30'000;   // inside the 21:00 window
        f.on_message((t_ms + 40) * 1'000'000, index1(1, t_ms, "50130.25"));
        auto [sum, n] = f.market().prints(t_ms, t_ms);
        CHECK(n == 1 && sum == 50130.25);
    });

    test("a new connection: books untrusted at once, everything subscribed again, new sids", [] {
        MarketFeedState f = ready_feed();
        f.on_disconnected();
        EQ(f.trusted(), size_t(0));
        CHECK(!f.subscribed());
        auto cmds = f.on_connected(2, kT0 + 10 * kSec);
        EQ(cmds.size(), size_t(3));
        CHECK(has(cmds[2], "\"subscribe\"") && has(cmds[2], ticker(50000)) && has(cmds[2], ticker(50100)));
        f.on_message(kT0 + 11 * kSec, subscribed("orderbook_delta", 4));
        // The new subscription's numbering starts afresh: no gap against the old one's.
        f.on_message(kT0 + 11 * kSec, snap(1, 50000, 30, {{"0.4000", "5.00"}}, {}, 4));
        f.on_message(kT0 + 11 * kSec, snap(2, 50100, 31, {{"0.3000", "2.00"}}, {}, 4));
        CHECK(f.all_trusted());
        EQ(f.gaps(), uint64_t(0));
    });

    test("markets closed over an hour ago are forgotten; those just closed are kept, and never asked for", [] {
        MarketFeedState f = ready_feed();
        f.take_notes();
        // 21:00:30: the 21:00 event has closed and the next one is listed. A lost message asks only for the open one.
        const std::string next = "KXBTCD-26DEC2717-T50000.00";
        const std::string next_json = "{\"ticker\":\"" + next + "\",\"event_ticker\":\"KXBTCD-26DEC2717\",\"status\":\"active\","
                                      "\"strike_type\":\"greater\",\"floor_strike\":50000.00,\"open_time\":\"2026-12-27T21:00:00Z\","
                                      "\"close_time\":\"2026-12-27T22:00:00Z\"}";
        const int64_t t1 = kT0 + 3630 * kSec;
        auto cmds = f.set_markets(rest_list({next_json}), t1);
        CHECK(cmds.size() == 1 && has(cmds[0], "add_markets") && has(cmds[0], next));
        EQ(f.wanted(), std::set<std::string>{next});
        CHECK(f.books().market(ticker(50000)) != nullptr);   // closed 30 seconds ago: kept
        f.on_message(t1, ok(1, 3));
        f.on_message(t1, ok(1, 4));
        f.lose_next_book_message();
        f.on_message(t1 + kSec, delta(5, 50000, 30, "0.4000", "-5.00", "yes"));
        cmds = f.on_message(t1 + kSec, delta(6, 50000, 31, "0.4000", "1.00", "yes"));
        EQ(f.gaps(), uint64_t(1));
        CHECK(cmds.size() == 1 && has(cmds[0], "get_snapshot") && has(cmds[0], next) && !has(cmds[0], ticker(50000)));
        // 22:00:30: the 21:00 event closed over an hour ago and is forgotten; the 22:00 event closed 30 seconds ago.
        f.set_markets(rest_list({}), kT0 + 7230 * kSec);
        CHECK(f.books().market(ticker(50000)) == nullptr && f.books().market(ticker(50100)) == nullptr);
        CHECK(f.books().market(next) != nullptr);
        EQ(f.books().markets(), size_t(1));
    });

    test("an error from Kalshi is counted and kept for the caller", [] {
        MarketFeedState f = ready_feed();
        f.on_message(kT0 + 6, R"({"id":3,"type":"error","msg":{"code":8,"msg":"Unknown channel name"}})");
        EQ(f.errors(), uint64_t(1));
        CHECK(has(f.error(), "Unknown channel name"));
        f.on_message(kT0 + 7, "not json");
        EQ(f.errors(), uint64_t(1));
    });

    test("Kalshi's REST copy of a book, compared with ours", [] {
        auto d = parse_rest_book(R"({"orderbook_fp":{"no_dollars":[["0.0100","2747.00"],["0.0200","10152.00"]],"yes_dollars":[["0.0100","303581.00"]]}})");
        CHECK(d && d->no.size() == 2 && d->no.at(200) == 1015200 && d->yes.at(100) == 30358100);
        auto empty = parse_rest_book(R"({"orderbook_fp":{"no_dollars":null,"yes_dollars":[]}})");
        CHECK(empty && empty->yes.empty() && empty->no.empty());
        auto missing = parse_rest_book(R"({"orderbook_fp":{}})");
        CHECK(missing && missing->yes.empty());
        CHECK(!parse_rest_book(R"({"orderbook":{}})"));
        CHECK(!parse_rest_book(R"({"orderbook_fp":{"yes_dollars":[["1.5000","1.00"]]}})"));
        CHECK(!parse_rest_book("not json"));

        MarketFeedState f = ready_feed();
        auto ours = f.books().depth(ticker(50000));
        auto theirs = parse_rest_book(R"({"orderbook_fp":{"yes_dollars":[["0.4000","5.00"]],"no_dollars":[["0.5500","7.00"]]}})");
        CHECK(ours && theirs && *ours == *theirs);
        auto other = parse_rest_book(R"({"orderbook_fp":{"yes_dollars":[["0.4000","4.00"]],"no_dollars":[["0.5500","7.00"]]}})");
        CHECK(other && !(*ours == *other));
        f.lose_next_book_message();
        f.on_message(kT0 + 6, delta(3, 50000, 12, "0.4100", "3.00", "yes"));
        f.on_message(kT0 + 7, delta(4, 50000, 13, "0.4100", "3.00", "yes"));
        CHECK(!f.books().depth(ticker(50000)));
        CHECK(!f.books().level(ticker(50000), true, 4000));
    });

    std::printf("\n%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
