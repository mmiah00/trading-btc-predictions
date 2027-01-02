// Tests for the engine's core, which needs no network: build/engine_tests <path to research/calendar/releases.csv>
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "money.hpp"
#include "orders.hpp"
#include "probe.hpp"
#include "rest.hpp"
#include "risk.hpp"
#include "schedule.hpp"
#include "signer.hpp"
#include "tokens.hpp"
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>
#include <fstream>
#include <functional>
#include <string>
#include <unistd.h>

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define EQ(a, b) do { ++checks; auto va = (a); auto vb = (b); if (!(va == vb)) { ++failures; \
    std::printf("  FAILED %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)
static void test(const char* name, const std::function<void()>& f) {
    int before = failures;
    f();
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

static Intent no_order(const std::string& cid, const std::string& event, int64_t price = 8200) {
    Intent i;
    i.client_id = cid; i.event = event; i.ticker = event + "-T49999.99"; i.side = Buy::No; i.price_e4 = price; i.count_e2 = 100;
    return i;
}


// Checks a signature from Signer against the public half of `k`.
static bool verifies(EVP_PKEY* k, const std::string& b64, const std::string& msg) {
    std::vector<unsigned char> sig(b64.size());
    int n = EVP_DecodeBlock(sig.data(), reinterpret_cast<const unsigned char*>(b64.data()), int(b64.size()));
    if (n < 0) return false;
    n -= int(std::count(b64.begin(), b64.end(), '='));
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_PKEY_CTX* pc = nullptr;
    bool rsa = EVP_PKEY_base_id(k) == EVP_PKEY_RSA;
    if (EVP_DigestVerifyInit(ctx.get(), &pc, rsa ? EVP_sha256() : nullptr, nullptr, k) != 1) return false;
    if (rsa && (EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PSS_PADDING) != 1 || EVP_PKEY_CTX_set_rsa_pss_saltlen(pc, 32) != 1)) return false;
    return EVP_DigestVerify(ctx.get(), sig.data(), size_t(n), reinterpret_cast<const unsigned char*>(msg.data()), msg.size()) == 1;
}

static void signer_case(EVP_PKEY* k) {
    char dir[] = "/tmp/engine_key_XXXXXX";
    CHECK(mkdtemp(dir));
    std::string id = std::string(dir) + "/key_id", pem = std::string(dir) + "/private_key.pem";
    { std::ofstream(id) << "test-key\n"; }
    FILE* f = std::fopen(pem.c_str(), "w");
    PEM_write_PrivateKey(f, k, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(f);
    chmod(pem.c_str(), 0644);
    bool refused = false;
    try { Signer s(id, pem); } catch (const std::exception&) { refused = true; }
    CHECK(refused);
    chmod(pem.c_str(), 0600);
    Signer s(id, pem);
    auto h = s.headers("POST", "/trade-api/v2/portfolio/events/orders", 1798405200123);
    EQ(h.size(), size_t(3));
    EQ(h[0].first, std::string("KALSHI-ACCESS-KEY")); EQ(h[0].second, std::string("test-key"));
    EQ(h[2].first, std::string("KALSHI-ACCESS-TIMESTAMP")); EQ(h[2].second, std::string("1798405200123"));
    CHECK(verifies(k, h[1].second, "1798405200123POST/trade-api/v2/portfolio/events/orders"));
    CHECK(!verifies(k, h[1].second, "1798405200124POST/trade-api/v2/portfolio/events/orders"));
    CHECK(!verifies(k, h[1].second, "1798405200123DELETE/trade-api/v2/portfolio/events/orders"));
    unlink(id.c_str()); unlink(pem.c_str()); rmdir(dir);
}

int main(int argc, char** argv) {
    std::string calendar = argc > 1 ? argv[1] : "../research/calendar/releases.csv";

    test("money: fixed-point strings, both ways", [] {
        EQ(money::price_e4("0.56").value(), 5600); EQ(money::price_e4("0.5600").value(), 5600); EQ(money::price_e4("0.560000").value(), 5600);
        EQ(money::count_e2("1.00").value(), 100); EQ(money::count_e2("-3.00").value(), -300); EQ(money::count_e2("12").value(), 1200);
        CHECK(!money::price_e4("0.56001")); CHECK(!money::price_e4("")); CHECK(!money::price_e4(".")); CHECK(!money::price_e4("1e-3"));
        EQ(money::price_str(5600), std::string("0.5600")); EQ(money::price_str(5), std::string("0.0005")); EQ(money::count_str(-300), std::string("-3.00"));
    });

    test("money: the fee is rounded up to the cent on each order", [] {
        EQ(money::taker_fee_cents(5000, 100), 2);       // 1.75 cents for one contract at 50 cents
        EQ(money::taker_fee_cents(5000, 10000), 175);   // 100 contracts: 1.75 each
        EQ(money::taker_fee_cents(500, 100), 1);        // about 0.33 cents at 5 cents
        EQ(money::taker_fee_cents(8200, 100), 2);       // 1.03 cents
        EQ(money::taker_fee_cents(9000, 100), 1);       // 0.63 cents
        EQ(money::taker_fee_cents(1800, 100), money::taker_fee_cents(8200, 100));
        EQ(money::taker_fee_e4(100, 100), 7);           // $0.0007, as the demo charged for one contract at 1 cent
        EQ(money::taker_fee_e4(5000, 100), 175);        // $0.0175
        EQ(money::taker_fee_e4(8200, 100), 104);        // $0.010332 rounds up to $0.0104
        EQ(money::taker_fee_e4(5000, 10000), 17500);
    });

    test("schedule: New York time through clock changes", [] {
        EQ(ny_to_utc("2025-01-15", "08:30"), int64_t(1736947800));   // EST: 13:30 UTC
        EQ(ny_to_utc("2025-07-15", "08:30"), int64_t(1752582600));   // EDT: 12:30 UTC
        NyTime t = ny_time(1798405200);                               // Sunday Dec 27, 2026, 21:00 UTC
        EQ(t.wday, 0); EQ(t.seconds, 16 * 3600); EQ(t.day, 27u);
    });

    test("schedule: the Thursday pause, the final minute, release hours", [] {
        Schedule s({1799280000 + 13 * 3600 + 1800});                  // a release at 08:30 ET on Thursday Jan 7, 2027
        const int64_t thu = 1799280000;                               // Jan 7, 2027 00:00 UTC (EST: 19:00 the day before)
        CHECK(s.thursday_pause(thu + 8 * 3600 + 1800));               // 03:30 ET
        CHECK(s.thursday_pause(thu + 7 * 3600 + 59 * 60 + 30));       // 02:59:30 ET, within the margin
        CHECK(!s.thursday_pause(thu + 7 * 3600 + 58 * 60));           // 02:58 ET
        CHECK(s.thursday_pause(thu + 10 * 3600 + 30));                // 05:00:30 ET
        CHECK(!s.thursday_pause(thu + 10 * 3600 + 90));               // 05:01:30 ET
        int64_t rel = thu + 13 * 3600 + 1800;
        CHECK(s.release_hour(rel + 1800)); CHECK(s.release_hour(rel + 3600)); CHECK(!s.release_hour(rel)); CHECK(!s.release_hour(rel + 3601));
        int64_t close = 1798405200, open = close - 3600;              // a Sunday hour, no release
        Schedule quiet({close + 86400 * 400});
        Window w = quiet.at(close - 1800, open, close); CHECK(w.open_orders && w.keep_resting);
        w = quiet.at(close - 70, open, close); CHECK(!w.open_orders && !w.keep_resting);
        w = quiet.at(close - 4000, close - 86400, close); CHECK(!w.open_orders);
        w = quiet.at(close - 1800, close - 900, close); CHECK(!w.open_orders);
        w = s.at(rel + 1800 - 1200, rel - 3600, rel + 1800); CHECK(!w.open_orders && !w.keep_resting);
        w = s.at(thu + 9 * 3600 - 1200, thu + 9 * 3600 - 3600, thu + 9 * 3600); CHECK(!w.open_orders && w.keep_resting);   // paused
        Schedule old({close - 86400});
        CHECK(!old.at(close - 1800, open, close).open_orders);       // calendar ran out
    });

    test("schedule: settlement time from a ticker", [] {
        EQ(event_close_s("KXBTCD-26DEC2718"), int64_t(1798412400));                 // 23:00 UTC
        EQ(event_close_s("KXBTCD-26DEC2718-T49999.99"), int64_t(1798412400));
        EQ(event_close_s("KXBTCD-27JUL0400"), ny_to_utc("2027-07-04", "00:00"));
        CHECK(!event_close_s("KXBTCD-26DEX2718")); CHECK(!event_close_s("KXBTCD")); CHECK(!event_close_s("KXBTCD-26DEC27181"));
        CHECK(!event_close_s("KXBTCD-26DEC2725"));
    });

    test("schedule: the release calendar loads, without cancelled releases", [&] {
        auto r = load_releases(calendar);
        EQ(r.size(), size_t(238));
        bool cpi = false;
        for (auto t : r) cpi |= t == 1736947800;
        CHECK(cpi);
    });

    test("orders: taking orders that fill, don't fill, or time out", [] {
        Orders o;
        CHECK(o.add(no_order("a", "E1"), 1)); CHECK(o.sent("a", 2)); CHECK(o.created("a", "oa", 100, 0, 3));
        EQ(o.find("a")->state, State::Filled); EQ(o.event_risk_cents("E1"), int64_t(84));   // 82 cents plus a 2-cent fee
        CHECK(o.add(no_order("b", "E2"), 1)); CHECK(o.sent("b", 2)); CHECK(o.created("b", "ob", 0, 0, 3));
        EQ(o.find("b")->state, State::Canceled); EQ(o.event_risk_cents("E2"), int64_t(0));
        CHECK(o.add(no_order("c", "E3"), 1)); CHECK(o.sent("c", 2)); CHECK(o.unknown("c", 3));
        EQ(o.event_risk_cents("E3"), int64_t(84));                                          // unknown counts as filled
        CHECK(o.missing("c", 4)); EQ(o.find("c")->state, State::Rejected); EQ(o.event_risk_cents("E3"), int64_t(0));
        CHECK(o.add(no_order("d", "E4"), 1)); CHECK(o.sent("d", 2)); CHECK(o.unknown("d", 3));
        CHECK(o.status("od", "d", "executed", 100, 0, 10, 4)); EQ(o.find("d")->state, State::Filled);
        EQ(o.by_order_id("od")->intent.client_id, std::string("d"));
        // Kalshi's WebSocket says canceled just before the reply refusing the order (a post-only order that crossed).
        CHECK(o.add(no_order("e", "E5"), 1)); CHECK(o.sent("e", 2)); CHECK(o.status("oe", "e", "canceled", 0, 0, 10, 3));
        CHECK(o.rejected("e", "invalid_order: post only cross", 4));
        EQ(o.find("e")->state, State::Canceled); EQ(o.find("e")->note, std::string("invalid_order: post only cross"));
        EQ(o.event_risk_cents("E5"), int64_t(0));
        EQ(o.total_risk_cents(), int64_t(168));
    });

    test("orders: a resting order, a fill racing its cancel, and stale updates", [] {
        Orders o;
        Intent i = no_order("r", "E1"); i.rest = true; i.count_e2 = 200;
        CHECK(o.add(i, 1)); CHECK(o.sent("r", 2)); CHECK(o.created("r", "or", 0, 200, 3)); EQ(o.find("r")->state, State::Resting);
        CHECK(o.status("or", "r", "resting", 0, 200, 100, 4));
        CHECK(o.cancel_sent("r", 5)); EQ(o.find("r")->state, State::CancelPending);
        CHECK(o.fill("t1", "or", "r", 100, 0, 6)); EQ(o.find("r")->state, State::CancelPending); EQ(o.find("r")->filled_e2, int64_t(100));
        CHECK(o.fill("t1", "or", "r", 100, 0, 7)); EQ(o.find("r")->filled_e2, int64_t(100));   // duplicate ignored
        CHECK(o.status("or", "r", "canceled", 100, 0, 300, 8)); EQ(o.find("r")->state, State::Canceled);
        CHECK(o.status("or", "r", "resting", 0, 200, 200, 9)); EQ(o.find("r")->state, State::Canceled);   // older than the cancel: ignored
        EQ(o.event_risk_cents("E1"), int64_t((100 * 8200 + 9999) / 10000 + money::taker_fee_cents(8200, 100)));
        o.settled("E1"); CHECK(!o.find("r"));
    });

    test("orders: a fill that arrives before the acknowledgment", [] {
        Orders o;
        CHECK(o.add(no_order("f", "E1"), 1)); CHECK(o.sent("f", 2));
        CHECK(o.fill("t9", "of", "f", 100, 200, 3)); EQ(o.find("f")->state, State::Filled);
        CHECK(o.created("f", "of", 100, 0, 4)); EQ(o.find("f")->state, State::Filled); EQ(o.find("f")->fees_e4, int64_t(200));
    });

    test("orders: anomalies are reported", [] {
        Orders o;
        CHECK(o.add(no_order("x", "E1"), 1)); CHECK(!o.add(no_order("x", "E1"), 1)); CHECK(!o.sent("nope", 1));
        CHECK(o.sent("x", 2)); CHECK(!o.sent("x", 3)); CHECK(!o.cancel_sent("x", 3));
        CHECK(o.created("x", "ox", 100, 0, 4)); CHECK(!o.cancel_sent("x", 5)); CHECK(!o.created("x", "other", 0, 0, 5));
        CHECK(!o.fill("t", "someone-else", "", 100, 0, 6));      // not our order
        CHECK(!o.status("", "", "weird", 0, 0, 0, 6));
        CHECK(o.add(no_order("y", "E1"), 1)); CHECK(o.sent("y", 2)); CHECK(o.unknown("y", 3)); CHECK(o.missing("y", 4));
        CHECK(!o.status("oy", "y", "resting", 0, 100, 5, 5));    // we had given it up, but Kalshi has it: anomaly, Kalshi believed
        EQ(o.find("y")->state, State::Resting);
    });

    test("risk: limits for a $25 account", [] {
        Orders o; RiskGate g;
        Intent a = no_order("a", "E1");
        CHECK(!g.check(a, o, 400, 2500).ok);                     // no basis yet: nothing goes out
        g.set_basis(2500);
        EQ(g.event_loss_cents(), int64_t(100)); EQ(g.open_risk_cents(), int64_t(200)); EQ(g.daily_stop_cents(), int64_t(2500));
        CHECK(g.check(a, o, 400, 2500).ok);
        CHECK(!g.check(a, o, 300, 2500).ok);                     // more than a quarter of 3 displayed contracts
        Intent two = a; two.count_e2 = 200; CHECK(!g.check(two, o, 1000, 2500).ok);   // two contracts at 84 cents: over $1
        Intent odd = a; odd.price_e4 = 8250; CHECK(!g.check(odd, o, 1000, 2500).ok);
        CHECK(!g.check(a, o, 400, 50).ok);                       // not enough cash
        o.add(a, 1); o.sent("a", 2); o.created("a", "oa", 100, 0, 3);
        CHECK(!g.check(no_order("b", "E1"), o, 400, 2500).ok);   // a second 84 cents on the same event is over $1
        CHECK(g.check(no_order("b", "E2", 1500), o, 400, 2500).ok);
        o.add(no_order("c", "E3"), 1);
        CHECK(!g.check(no_order("d", "E4"), o, 400, 2500).ok);   // 84 + 84 + 84 is over $2 at risk
        Intent rest = no_order("e", "E5", 500); rest.rest = true; CHECK(g.check(rest, o, 0, 2500).ok);   // resting: displayed size irrelevant
        g.realized(-2400, 1798405200); CHECK(g.halted().empty());
        g.realized(-100, 1798405200 + 60); CHECK(!g.halted().empty()); CHECK(!g.check(rest, o, 0, 2500).ok);
        EQ(g.today_cents(1798405200 + 86400), int64_t(0));
    });

    test("risk: the limits are shares of the basis, whatever the amount", [] {
        Orders o; RiskGate g;
        g.set_basis(10'000);                                      // $100: $4 on one event, $8 at once, $100 in a day
        Intent four = no_order("a", "E1"); four.count_e2 = 400; four.rest = true;
        CHECK(g.check(four, o, 0, 10'000).ok);                    // 4 x 84 cents + fee = $3.40
        Intent five = four; five.count_e2 = 500; CHECK(!g.check(five, o, 0, 10'000).ok);   // $4.25: over $4
        RiskGate late;                                            // losses recorded before the basis is known
        late.realized(-2600, 1798405200); CHECK(late.halted().empty());
        late.set_basis(2500); CHECK(!late.halted().empty());      // then checked: over $25 today
    });

    test("risk: each strategy's limit on one event, and the account's while two strategies run", [] {
        Orders o;
        Limits two;
        two.account_event_pct = 8;                                // E9-M and E10-M both running (Decision 94)
        RiskGate g(two);
        g.set_basis(2500);                                        // $1 on one event for each strategy, $2 for the account
        EQ(g.event_loss_cents(), int64_t(100)); EQ(g.account_event_loss_cents(), int64_t(200)); EQ(g.open_risk_cents(), int64_t(200));
        Intent a = no_order("e9m-1-1", "E1"); a.rest = true;
        o.add(a, 1);                                              // E9-M has 82 cents and its fee at risk on E1
        Intent b = no_order("e10m-1-1", "E1"); b.rest = true;
        CHECK(g.check(b, o, 0, 2500).ok);                         // E10-M's own $1 is untouched: $1.68 for the account
        Intent c = no_order("e9m-1-2", "E1"); c.rest = true;
        EQ(g.check(c, o, 0, 2500).why, std::string("event loss limit"));   // E9-M's second is over its $1
        o.add(b, 2);
        Intent d = no_order("demo-1", "E1", 3500); d.rest = true;
        EQ(g.check(d, o, 0, 2500).why, std::string("the account's event loss limit"));   // $1.68 and 37 cents more is over $2
        RiskGate alone;
        alone.set_basis(2500);                                    // one strategy: the account's limit is the same $1
        Orders one;
        one.add(a, 1);
        EQ(alone.check(b, one, 0, 2500).why, std::string("the account's event loss limit"));
    });

    test("tokens: cancels keep a reserve", [] {
        TokenBucket b(100, 100, 20);
        int creates = 0;
        while (b.take(cost::create, false, 1)) ++creates;
        EQ(creates, 8);
        int cancels = 0;
        while (b.take(cost::cancel, true, 1)) ++cancels;
        EQ(cancels, 10);
        CHECK(!b.take(cost::create, false, 1 + 100'000'000));    // 0.1 s refills 10, still under the reserve
        CHECK(b.take(cost::create, false, 1 + 300'000'000));
        b.drain(2'000'000'000); CHECK(!b.take(cost::cancel, true, 2'000'000'000));
    });

    test("kalshi: order bodies", [] {
        Intent i = no_order("e-1", "KXBTCD-26DEC2717");
        EQ(create_order_body(i), std::string("{\"ticker\":\"KXBTCD-26DEC2717-T49999.99\",\"side\":\"ask\",\"count\":\"1.00\",\"price\":\"0.1800\","
                                             "\"time_in_force\":\"immediate_or_cancel\",\"self_trade_prevention_type\":\"taker_at_cross\","
                                             "\"client_order_id\":\"e-1\",\"cancel_order_on_pause\":true}"));
        Intent y = i; y.side = Buy::Yes; y.price_e4 = 1500; y.rest = true; y.expire_s = 1798405140;
        EQ(create_order_body(y, "g1"), std::string("{\"ticker\":\"KXBTCD-26DEC2717-T49999.99\",\"side\":\"bid\",\"count\":\"1.00\",\"price\":\"0.1500\","
                                                   "\"time_in_force\":\"good_till_canceled\",\"post_only\":true,\"expiration_time\":1798405140,"
                                                   "\"self_trade_prevention_type\":\"taker_at_cross\",\"client_order_id\":\"e-1\","
                                                   "\"cancel_order_on_pause\":true,\"order_group_id\":\"g1\"}"));
    });

    test("kalshi: what a reply means", [] {
        EQ(classify(201, "{}").kind, Reply::Accepted);
        EQ(classify(0, "").kind, Reply::Unknown);
        EQ(classify(503, "{\"error\":{\"code\":\"service_unavailable\"}}").kind, Reply::Unknown);
        EQ(classify(429, "{\"error\":{\"code\":\"too_many_requests\",\"message\":\"too many requests\"}}").kind, Reply::RateLimited);
        EQ(classify(409, "{\"error\":{\"code\":\"trading_is_paused\"}}").kind, Reply::Paused);
        EQ(classify(409, "{\"error\":{\"code\":\"order_already_exists\"}}").kind, Reply::Unknown);
        Reply r = classify(400, "{\"error\":{\"code\":\"insufficient_balance\",\"message\":\"x\",\"details\":\"\"}}");
        EQ(r.kind, Reply::Rejected); EQ(r.code, std::string("insufficient_balance"));
        Reply pc = classify(400, "{\"error\":{\"code\":\"invalid_order\",\"message\":\"invalid order\",\"details\":\"post only cross\"}}");
        EQ(pc.kind, Reply::Rejected); EQ(pc.detail, std::string("post only cross"));
        EQ(classify(400, "{\"code\":\"invalid_parameters\",\"message\":\"bad json\"}").code, std::string("invalid_parameters"));
    });

    test("kalshi: reading replies and messages", [] {
        auto c = parse_created("{\"order_id\":\"o1\",\"client_order_id\":\"e-1\",\"fill_count\":\"1.00\",\"remaining_count\":\"0.00\","
                               "\"average_fill_price\":\"0.8200\",\"average_fee_paid\":\"0.0200\",\"ts_ms\":1798405200123}");
        CHECK(c && c->order_id == "o1" && c->fill_e2 == 100 && c->remaining_e2 == 0);
        auto u = parse_user_order("{\"type\":\"user_order\",\"sid\":3,\"msg\":{\"order_id\":\"o1\",\"client_order_id\":\"e-1\",\"ticker\":\"T\","
                                  "\"status\":\"resting\",\"fill_count_fp\":\"0.00\",\"remaining_count_fp\":\"2.00\",\"last_updated_ts_ms\":1798405200999}}");
        CHECK(u && u->status == "resting" && u->remaining_e2 == 200 && u->kalshi_ms == 1798405200999);
        CHECK(!parse_user_order("{\"type\":\"fill\",\"msg\":{}}"));
        auto f = parse_fill("{\"type\":\"fill\",\"sid\":2,\"msg\":{\"trade_id\":\"t1\",\"order_id\":\"o1\",\"client_order_id\":\"e-1\","
                            "\"market_ticker\":\"T\",\"book_side\":\"ask\",\"yes_price_dollars\":\"0.1800\",\"count_fp\":\"1.00\",\"fee_cost\":\"0.0200\",\"ts_ms\":5}}");
        CHECK(f && f->trade_id == "t1" && f->count_e2 == 100 && f->yes_price_e4 == 1800 && f->fee_e4 == 200 && f->book_side == "ask");
        std::string cursor;
        auto l = parse_orders_list("{\"orders\":[{\"order_id\":\"o1\",\"client_order_id\":\"e-1\",\"ticker\":\"T\",\"status\":\"canceled\","
                                   "\"fill_count_fp\":\"0.00\",\"remaining_count_fp\":\"0.00\",\"last_update_time\":\"2026-12-27T21:00:00.250Z\"}],"
                                   "\"cursor\":\"next\"}", &cursor);
        CHECK(l.size() == 1 && l[0].status == "canceled" && l[0].kalshi_ms == 1798405200250); EQ(cursor, std::string("next"));
        EQ(rfc3339_ms("2026-12-27T16:00:00-05:00"), int64_t(1798405200000)); EQ(rfc3339_ms("2026-12-27T21:00:00Z"), int64_t(1798405200000));
        EQ(rfc3339_ms("garbage"), int64_t(0));
    });

    test("ledger: a restart rebuilds the same orders, even after a line cut short", [] {
        char path[] = "/tmp/engine_journal_XXXXXX";
        int fd = mkstemp(path); close(fd);
        {
            Ledger l(path);
            Intent r = no_order("r", "E1"); r.rest = true;
            l.add(r, 1); l.sent("r", 2); l.created("r", "or", 0, 100, 3); l.cancel_sent("r", 4);
            l.add(no_order("a", "E2"), 5); l.sent("a", 6); l.unknown("a", 7);
            l.fill("t1", "or", "r", 100, 0, 8);
        }
        { std::ofstream out(path, std::ios::app); out << "{\"ns\":9,\"k\":\"sent\",\"ci"; }   // a crash mid-write
        {
            Ledger l(path);
            EQ(l.replayed(), size_t(8)); EQ(l.skipped(), size_t(1));
            EQ(l.orders().find("r")->state, State::Filled); EQ(l.orders().find("a")->state, State::Unknown);
            CHECK(l.missing("a", 10));
        }
        {
            Ledger l(path);
            EQ(l.skipped(), size_t(1)); EQ(l.orders().find("a")->state, State::Rejected);
        }
        unlink(path);
    });


    test("signer: signs time + method + path, with an Ed25519 or an RSA key", [] {
        EVP_PKEY* ed = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
        EVP_PKEY* rsa = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", size_t(2048));
        CHECK(ed && rsa);
        signer_case(ed);
        signer_case(rsa);
        EVP_PKEY_free(ed); EVP_PKEY_free(rsa);
    });

    test("kalshi: market lists and the balance", [] {
        std::string cursor = "old";
        auto qs = parse_markets("{\"cursor\":\"\",\"markets\":[{\"ticker\":\"KXBTCD-26DEC2718-T50299.99\",\"event_ticker\":\"KXBTCD-26DEC2718\","
                                "\"status\":\"active\",\"floor_strike\":50299.99,\"close_time\":\"2026-12-27T23:00:00Z\",\"yes_bid_dollars\":\"0.0000\","
                                "\"yes_ask_dollars\":\"0.1500\",\"yes_bid_size_fp\":\"0.00\",\"yes_ask_size_fp\":\"1.00\",\"exchange_index\":2},"
                                "{\"ticker\":\"X\",\"floor_strike\":50000}]}", &cursor);
        EQ(qs.size(), size_t(2)); EQ(cursor, std::string(""));
        CHECK(qs[0].event == "KXBTCD-26DEC2718" && qs[0].strike == 50299.99 && qs[0].close_ms == 1798412400000);
        CHECK(qs[0].yes_ask_e4 == 1500 && qs[0].ask_e2 == 100 && qs[0].bid_e2 == 0 && qs[0].exchange_index == 2);
        CHECK(qs[1].strike == 50000 && qs[1].exchange_index == -1);
        EQ(parse_balance("{\"balance\":2500,\"portfolio_value\":0,\"updated_ts\":1}").value_or(-1), int64_t(2500));
        CHECK(!parse_balance("{\"error\":{}}"));
        std::string b = "{\"balance\":10000,\"balance_breakdown\":[{\"balance\":\"75.0000\",\"exchange_index\":0},{\"balance\":\"25.0000\",\"exchange_index\":2}]}";
        EQ(parse_shard_balance(b, 2).value_or(-1), int64_t(2500));
        EQ(parse_shard_balance("{\"balance_breakdown\":[{\"balance\":\"24.9793\",\"exchange_index\":2}]}", 2).value_or(-1), int64_t(2497)); EQ(parse_shard_balance(b, 0).value_or(-1), int64_t(7500)); CHECK(!parse_shard_balance(b, 1));
        EQ(transfer_body(0, 2, 2500, "u-1"), std::string("{\"source\":\"event_contract\",\"destination\":\"event_contract\",\"amount\":250000,"
                                                        "\"source_exchange_shard\":0,\"destination_exchange_shard\":2,\"source_subaccount\":0,"
                                                        "\"destination_subaccount\":0,\"client_transfer_id\":\"u-1\"}"));
        auto o = parse_order("{\"order\":{\"order_id\":\"o1\",\"client_order_id\":\"c1\",\"status\":\"canceled\",\"fill_count_fp\":\"0.00\","
                             "\"remaining_count_fp\":\"0.00\",\"last_update_time\":\"2026-12-27T21:00:00Z\"}}");
        CHECK(o && o->status == "canceled" && o->kalshi_ms == 1798405200000);
        std::string cur;
        auto fs = parse_fills_list("{\"cursor\":\"c\",\"fills\":[{\"fill_id\":\"f1\",\"order_id\":\"o1\",\"ticker\":\"T\",\"count_fp\":\"1.00\","
                                   "\"yes_price_dollars\":\"0.1500\",\"fee_cost\":\"0.0100\",\"created_time\":\"2026-12-27T21:00:00Z\"}]}", &cur);
        CHECK(fs.size() == 1 && fs[0].trade_id == "f1" && fs[0].ticker == "T" && fs[0].fee_e4 == 100 && fs[0].ts_ms == 1798405200000); EQ(cur, std::string("c"));
    });

    test("rest: the real exchange is read-only, so anything but GET is refused before sending", [] {
        CHECK(!demo_venue().read_only);
        const KalshiVenue prod = prod_data_venue();
        CHECK(prod.read_only && prod.rest_host == prod.read_host && prod.rest_host.find("read") != std::string::npos);
        asio::io_context io;
        asio::ssl::context tls(asio::ssl::context::tls_client);
        Rest rest(tls, prod, nullptr);
        std::vector<std::string> refused;
        for (auto method : {beast::http::verb::post, beast::http::verb::delete_, beast::http::verb::put})
            asio::co_spawn(io, rest.call(method, "/portfolio/orders", "{}"), [&](std::exception_ptr e, HttpReply) {
                try {
                    if (e) std::rethrow_exception(e);
                } catch (const std::logic_error& x) {
                    refused.push_back(x.what());
                } catch (...) {
                }
            });
        io.run();   // no network: each call throws before connecting
        EQ(refused.size(), size_t(3));
        CHECK(!refused.empty() && refused[0] == "POST /portfolio/orders refused: production market data is read-only");
    });

    test("rest: the real exchange's trading venue takes writes on the trading host and reads on the read host", [] {
        const KalshiVenue t = prod_trading_venue(), d = prod_data_venue();
        CHECK(!t.read_only);
        EQ(t.rest_host, std::string("external-api.kalshi.com"));
        EQ(t.read_host, std::string("external-api-read.kalshi.com"));
        EQ(t.ws_host, d.ws_host);
        EQ(t.read_host, d.read_host);
        CHECK(t.prefix == "/trade-api/v2" && t.ws_path == "/trade-api/ws/v2");
        // A read-only copy refuses writes before sending, as the market data venue does.
        KalshiVenue ro = t;
        ro.read_only = true;
        asio::io_context io;
        asio::ssl::context tls(asio::ssl::context::tls_client);
        Rest rest(tls, ro, nullptr);
        bool refused = false;
        asio::co_spawn(io, rest.call(beast::http::verb::post, "/portfolio/events/orders", "{}"), [&](std::exception_ptr e, HttpReply) {
            try {
                if (e) std::rethrow_exception(e);
            } catch (const std::logic_error&) {
                refused = true;
            } catch (...) {
            }
        });
        io.run();
        CHECK(refused);
    });

    test("api keys: parsed from GET /api_keys, and only read plus write::trade may trade real money", [] {
        auto keys = parse_api_keys(
            "{\"api_keys\":[{\"api_key_id\":\"k1\",\"name\":\"engine\",\"scopes\":[\"read\",\"write::trade\"],\"key_type\":\"ed25519\","
            "\"subaccount\":null},{\"api_key_id\":\"k2\",\"name\":\"laptop\",\"scopes\":[\"read\",\"write\"],\"key_type\":\"rsa\"},"
            "{\"api_key_id\":\"k3\",\"name\":\"recorder\",\"scopes\":[\"read\"],\"key_type\":\"rsa\"},{\"name\":\"no id\"}]}");
        EQ(keys.size(), size_t(3));
        CHECK(keys.size() == 3 && keys[0].id == "k1" && keys[0].name == "engine" && keys[0].key_type == "ed25519" &&
              keys[0].scopes == std::vector<std::string>({"read", "write::trade"}));
        if (keys.size() == 3) {
            EQ(trading_key_problem(keys[0]), std::string());
            CHECK(trading_key_problem(keys[1]).find("full write access") != std::string::npos);
            CHECK(trading_key_problem(keys[2]).find("no write::trade") != std::string::npos);
        }
        auto with = [](std::vector<std::string> sc) { return trading_key_problem(ApiKey{"k", "n", "rsa", std::move(sc)}); };
        CHECK(with({"read", "write::trade", "write::transfer"}).find("write::transfer") != std::string::npos);   // moves money
        CHECK(with({"read", "write::trade", "write::transfer"}).find("full write") == std::string::npos);
        CHECK(with({"read", "write::trade", "write::block_trade_accept"}) != "");
        CHECK(with({"write::trade"}).find("can't read") != std::string::npos);
        CHECK(with({"read::portfolio_balance", "write::trade"}).find("can't read") != std::string::npos);
        EQ(with({"read", "read::portfolio_balance", "write::trade"}), std::string());
        CHECK(with({}) != "");
        CHECK(parse_api_keys("not json").empty() && parse_api_keys("{}").empty());
        EQ(api_key_body("engine", "-----BEGIN PUBLIC KEY-----\nAB\n-----END PUBLIC KEY-----\n", {"read", "write::trade"}),
           std::string("{\"name\":\"engine\",\"public_key\":\"-----BEGIN PUBLIC KEY-----\\u000aAB\\u000a-----END PUBLIC KEY-----\\u000a\","
                       "\"scopes\":[\"read\",\"write::trade\"]}"));
        EQ(parse_api_key_created("{\"api_key_id\":\"k9\"}"), std::string("k9"));
        EQ(parse_api_key_created("{}"), std::string());
    });

    test("latency probe: the 1c bid's strike is on the next event with 15 minutes left, with the highest YES bid of 30c or more", [] {
        const int64_t now = 1'798'405'200'000;   // 2026-12-27 21:00 UTC
        auto quote = [&](double strike, int64_t close_min, int64_t bid_c, int64_t bid_n = 5, std::string status = "active") {
            Quote q;
            q.ticker = "T" + std::to_string(int(strike));
            q.event = "E" + std::to_string(close_min);
            q.status = status;
            q.strike = strike;
            q.close_ms = now + close_min * 60'000;
            q.yes_bid_e4 = bid_c * 100;
            q.bid_e2 = bid_n * 100;
            q.yes_ask_e4 = bid_c ? (bid_c + 1) * 100 : 0;
            q.ask_e2 = 100;
            return q;
        };
        // 10 minutes left on the nearer event: skipped for the next one.
        std::vector<Quote> qs{quote(90000, 10, 95), quote(90000, 70, 60), quote(91000, 70, 80), quote(92000, 70, 80), quote(93000, 70, 20),
                              quote(89000, 70, 97, 0), quote(88000, 70, 99, 5, "closed")};
        auto p = probe_strike(qs, now);
        CHECK(p && p->ticker == "T91000");   // 80c, the lower of the two; 97c shows no size; 99c isn't active
        CHECK(!probe_strike({quote(90000, 70, 29), quote(91000, 70, 0, 0)}, now));
        CHECK(!probe_strike({}, now));
        p = probe_strike({quote(90000, 16, 40), quote(91000, 70, 90)}, now);
        CHECK(p && p->ticker == "T90000");   // the event settling next, even with a lower bid
        CHECK(!probe_strike({quote(90000, 16, 20), quote(91000, 70, 90)}, now));   // the next event has none: no later one
    });

    test("latency probe: median and 95th percentile by nearest rank", [] {
        auto s = latency_stats({});
        CHECK(s.n == 0 && s.median == 0 && s.p95 == 0 && s.max == 0);
        s = latency_stats({7});
        CHECK(s.n == 1 && s.median == 7 && s.p95 == 7 && s.max == 7);
        std::vector<double> v;
        for (int k = 100; k >= 1; --k) v.push_back(k);
        s = latency_stats(v);
        CHECK(s.n == 100 && s.median == 50 && s.p95 == 95 && s.max == 100);
        s = latency_stats({5, 1, 4, 2, 3});
        CHECK(s.median == 3 && s.p95 == 5 && s.max == 5);
        s = latency_stats({10, 20});
        CHECK(s.median == 10 && s.p95 == 20);
    });

    std::printf("\n%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
