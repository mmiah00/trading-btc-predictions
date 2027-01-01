// Tests for the account's private channels and the check against Kalshi's records, on hand-made messages in the
// formats docs.kalshi.com gives (checked December 29, 2026): build/account_tests
#include "account_state.hpp"
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "reconcile.hpp"
#include <cstdio>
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

// An event far in the future, so nothing counts as closed, and one long settled.
const std::string kOpen = "KXBTCD-30DEC3116", kClosed = "KXBTCD-26DEC2716";
constexpr int64_t kNow = 1798500000;  // December 29, 2026, about 01:20 UTC

struct Journal {
    char path[32] = "/tmp/account_journal_XXXXXX";
    Journal() { close(mkstemp(path)); }
    ~Journal() { unlink(path); }
};

static Intent order(const std::string& cid, const std::string& event, Buy side, double strike = 49999.99) {
    Intent i;
    char t[64];
    std::snprintf(t, sizeof t, "%s-T%.2f", event.c_str(), strike);
    i.client_id = cid;
    i.event = event;
    i.ticker = t;
    i.side = side;
    i.price_e4 = 500;
    i.count_e2 = 100;
    i.rest = true;
    return i;
}

static std::string user_order(const std::string& oid, const std::string& cid, const std::string& ticker, const std::string& status,
                              const char* fill, const char* remaining, int64_t ms) {
    return R"({"type":"user_order","sid":22,"msg":{"order_id":")" + oid + R"(","user_id":"u","ticker":")" + ticker +
           R"(","exchange_index":2,"status":")" + status + R"(","side":"yes","outcome_side":"yes","book_side":"bid",)"
           R"("yes_price_dollars":"0.0500","fill_count_fp":")" + fill + R"(","remaining_count_fp":")" + remaining +
           R"(","initial_count_fp":"1.00","client_order_id":")" + cid + R"(","last_updated_ts_ms":)" + std::to_string(ms) + "}}";
}

static std::string fill_msg(const std::string& trade, const std::string& oid, const std::string& cid, const std::string& ticker) {
    return R"({"type":"fill","sid":13,"msg":{"trade_id":")" + trade + R"(","order_id":")" + oid + R"(","client_order_id":")" + cid +
           R"(","market_ticker":")" + ticker + R"(","exchange_index":2,"is_taker":false,"side":"yes","ts_ms":1798500000000,)"
           R"("yes_price_dollars":"0.0500","count_fp":"1.00","fee_cost":"0.000000","action":"buy","post_position_fp":"1.00",)"
           R"("purchased_side":"yes","outcome_side":"yes","book_side":"bid"}})";
}

static std::string position_msg(const std::string& ticker, const char* pos) {
    return R"({"type":"market_position","sid":14,"msg":{"user_id":"u","market_ticker":")" + ticker + R"(","position_fp":")" + pos +
           R"(","position_cost_dollars":"0.050000","realized_pnl_dollars":"0.000000","fees_paid_dollars":"0.000000",)"
           R"("position_fee_cost_dollars":"0.000000","volume_fp":"1.00"}})";
}

int main() {
    test("one subscribe per channel; all four acknowledged means subscribed, until the connection ends", [] {
        auto cmds = AccountState::subscribe_commands();
        EQ(cmds.size(), size_t(4));
        EQ(cmds[0], std::string(R"({"id":1,"cmd":"subscribe","params":{"channels":["fill"]}})"));
        CHECK(cmds[1].find("\"user_orders\"") != std::string::npos && cmds[2].find("\"market_positions\"") != std::string::npos);
        EQ(cmds[3], std::string(R"({"id":4,"cmd":"subscribe","params":{"channels":["order_group_updates"]}})"));
        Journal j;
        Ledger l(j.path);
        AccountState a(l);
        EQ(a.on_message(R"({"type":"subscribed","id":1,"msg":{"channel":"fill","sid":13}})", 1), std::string("subscribed to fill"));
        a.on_message(R"({"type":"subscribed","id":2,"msg":{"channel":"user_orders","sid":22}})", 1);
        CHECK(!a.subscribed());
        a.on_message(R"({"type":"subscribed","id":3,"msg":{"channel":"market_positions","sid":14}})", 1);
        CHECK(!a.subscribed());
        a.on_message(R"({"type":"subscribed","id":4,"msg":{"channel":"order_group_updates","sid":21}})", 1);
        CHECK(a.subscribed());
        a.on_disconnect();
        CHECK(!a.subscribed());
        a.on_message(R"({"type":"error","id":1,"msg":{"code":9,"msg":"Authentication required"}})", 1);
        EQ(a.last_error(), std::string("Kalshi error 9: Authentication required"));
        EQ(a.on_message(R"({"type":"ok","id":4,"seq":7})", 1), std::string(""));
    });

    test("order updates go into the journal; stale ones are ignored; others' orders are noted", [] {
        Journal j;
        Ledger l(j.path);
        Intent i = order("e-1", kOpen, Buy::Yes);
        l.add(i, 1); l.sent("e-1", 2); l.created("e-1", "oid-1", 0, 100, 3);
        AccountState a(l);
        std::string line = a.on_message(user_order("oid-1", "e-1", i.ticker, "resting", "0.00", "1.00", 1000), 4);
        EQ(line, std::string("order e-1 resting, filled 0.00, remaining 1.00"));
        a.on_message(user_order("oid-1", "e-1", i.ticker, "canceled", "0.00", "0.00", 3000), 5);
        EQ(l.orders().find("e-1")->state, State::Canceled);
        a.on_message(user_order("oid-1", "e-1", i.ticker, "resting", "0.00", "1.00", 2000), 6);   // older than the cancel
        EQ(l.orders().find("e-1")->state, State::Canceled);
        EQ(a.orders_seen(), 3);
        CHECK(a.foreign().empty());
        line = a.on_message(user_order("oid-x", "web-1", i.ticker, "resting", "0.00", "1.00", 1000), 7);
        CHECK(line.find("order not ours") == 0);
        EQ(a.foreign().size(), size_t(1));
        // An update for an order sent but not yet acknowledged is matched by our client ID.
        Intent k = order("e-2", kOpen, Buy::Yes, 50099.99);
        l.add(k, 8); l.sent("e-2", 9);
        a.on_message(user_order("oid-2", "e-2", k.ticker, "resting", "0.00", "1.00", 1000), 10);
        EQ(l.orders().find("e-2")->state, State::Resting);
        EQ(l.orders().find("e-2")->order_id, std::string("oid-2"));
    });

    test("fills go into the journal once; a fill before the order's acknowledgment still matches; others' are noted", [] {
        Journal j;
        Ledger l(j.path);
        Intent i = order("e-1", kOpen, Buy::Yes);
        l.add(i, 1); l.sent("e-1", 2);   // no reply to the create yet
        AccountState a(l);
        std::string line = a.on_message(fill_msg("t-1", "oid-1", "e-1", i.ticker), 3);
        EQ(line, std::string("fill e-1 1.00 on " + i.ticker + " at YES 5.00c, fee $0.0000"));
        EQ(l.orders().find("e-1")->fill_sum_e2, int64_t(100));
        EQ(l.orders().find("e-1")->order_id, std::string("oid-1"));
        line = a.on_message(fill_msg("t-1", "oid-1", "e-1", i.ticker), 4);
        CHECK(line.find("(seen already)") != std::string::npos);
        EQ(l.orders().find("e-1")->fill_sum_e2, int64_t(100));
        EQ(a.fills_seen(), 2);
        line = a.on_message(fill_msg("t-9", "oid-9", "", i.ticker), 5);
        CHECK(line.find("fill not ours") == 0);
        EQ(a.foreign().size(), size_t(1));
        a.clear_foreign();
        CHECK(a.foreign().empty());
    });

    test("fills replayed from the journal after a restart are still seen once", [] {
        Journal j;
        Intent i = order("e-1", kOpen, Buy::Yes);
        {
            Ledger l(j.path);
            l.add(i, 1); l.sent("e-1", 2); l.created("e-1", "oid-1", 0, 100, 3);
            AccountState a(l);
            a.on_message(fill_msg("t-1", "oid-1", "e-1", i.ticker), 4);
        }
        Ledger l(j.path);
        AccountState a(l);
        CHECK(a.on_message(fill_msg("t-1", "oid-1", "e-1", i.ticker), 5).find("(seen already)") != std::string::npos);
        EQ(l.orders().find("e-1")->fill_sum_e2, int64_t(100));
    });

    test("positions: from the WebSocket and from REST, in contracts and micro-dollars", [] {
        Journal j;
        Ledger l(j.path);
        AccountState a(l);
        const std::string t = kOpen + "-T49999.99";
        EQ(a.on_message(position_msg(t, "-2.00"), 1), std::string("position " + t + " -2.00"));
        EQ(a.positions().at(t).position_e2, int64_t(-200));
        EQ(a.positions().at(t).cost_e6, int64_t(50000));
        auto p = parse_positions(R"({"cursor":"","event_positions":[],"market_positions":[{"ticker":")" + t +
                                     R"(","exchange_index":2,"total_traded_dollars":"0.050000","position_fp":"1.00",)"
                                     R"("market_exposure_dollars":"0.050000","realized_pnl_dollars":"0.000000","fees_paid_dollars":"0.000700",)"
                                     R"("last_updated_ts":"2026-12-29T01:00:00Z","netting_enabled":true}]})",
                                 nullptr);
        EQ(p.size(), size_t(1));
        a.set_positions(p);
        EQ(a.positions().at(t).position_e2, int64_t(100));
        EQ(a.positions().at(t).fees_e6, int64_t(700));
        a.set_positions({});
        CHECK(a.positions().empty());
        CHECK(!parse_market_position(R"({"type":"market_position","msg":{"market_ticker":"X"}})"));
    });

    test("compare: the journal's positions against Kalshi's; closed events are left out", [] {
        Journal j;
        Ledger l(j.path);
        Intent y = order("e-1", kOpen, Buy::Yes), n = order("e-2", kOpen, Buy::No, 50099.99), old = order("e-3", kClosed, Buy::Yes);
        for (auto* i : {&y, &n, &old}) {
            l.add(*i, 1); l.sent(i->client_id, 2); l.created(i->client_id, "oid-" + i->client_id, 0, 100, 3);
            l.fill("t-" + i->client_id, "oid-" + i->client_id, i->client_id, 100, 0, 4);
        }
        AccountState a(l);
        auto jp = a.journal_positions();
        EQ(jp.at(y.ticker), int64_t(100));
        EQ(jp.at(n.ticker), int64_t(-100));   // NO counts as negative, as Kalshi writes it
        // Kalshi agrees on the open event and no longer lists the settled one.
        a.set_positions({{y.ticker, 100, 0, 0, 0}, {n.ticker, -100, 0, 0, 0}});
        CHECK(a.compare(kNow).empty());
        // A position the journal doesn't know, and a missing one.
        a.set_positions({{y.ticker, 200, 0, 0, 0}});
        auto d = a.compare(kNow);
        EQ(d.size(), size_t(2));
        CHECK(d[0].find("Kalshi has 2.00") != std::string::npos && d[0].find("the journal 1.00") != std::string::npos);
        CHECK(d[1].find(n.ticker + ": Kalshi has 0.00") == 0);
        // Kalshi reports an order executed, but its fill hasn't been recorded.
        Intent z = order("e-4", kOpen, Buy::Yes, 50199.99);
        l.add(z, 5); l.sent("e-4", 6); l.created("e-4", "oid-e-4", 0, 100, 7);
        l.status("oid-e-4", "e-4", "executed", 100, 0, 1000, 8);
        a.set_positions({{y.ticker, 100, 0, 0, 0}, {n.ticker, -100, 0, 0, 0}, {z.ticker, 100, 0, 0, 0}});
        d = a.compare(kNow);
        EQ(d.size(), size_t(1));
        CHECK(d[0].find("order e-4: Kalshi reported 1.00 filled, but recorded fills add up to 0.00") == 0);
    });

    test("order group requests and replies in Kalshi's formats", [] {
        EQ(order_group_body(1, 2), std::string(R"({"contracts_limit":1,"exchange_index":2})"));
        EQ(parse_order_group_created(R"({"order_group_id":"og-1","subaccount":0,"exchange_index":2})"), std::string("og-1"));
        EQ(parse_order_group_created(R"({"error":{"code":"bad"}})"), std::string(""));
        auto list = parse_order_groups(R"({"order_groups":[{"id":"og-1","contracts_limit_fp":"1.00","is_auto_cancel_enabled":false,)"
                                       R"("exchange_index":2},{"id":"og-2","contracts_limit_fp":"5.00","is_auto_cancel_enabled":true,"exchange_index":0}]})");
        EQ(list.size(), size_t(2));
        EQ(list[0].id, std::string("og-1"));
        EQ(list[0].limit_e2, int64_t(100));
        EQ(list[0].exchange_index, int64_t(2));
        CHECK(!list[0].triggered && list[1].triggered);
        EQ(parse_order_groups(R"({"order_groups":[]})").size(), size_t(0));
        auto one = parse_order_group(R"({"is_auto_cancel_enabled":true,"contracts_limit_fp":"1.00","orders":["o-1","o-2"],"exchange_index":2})", "og-1");
        CHECK(one && one->id == "og-1" && one->triggered && one->orders.size() == 2 && one->orders[1] == "o-2");
        CHECK(!parse_order_group(R"({"error":{"code":"not_found"}})", "og-1"));
        auto u = parse_group_update(R"({"type":"order_group_updates","sid":21,"seq":7,"msg":{"event_type":"limit_updated",)"
                                    R"("order_group_id":"og_123","contracts_limit_fp":"150.00","ts_ms":1733047200000}})");
        CHECK(u && u->event_type == "limit_updated" && u->id == "og_123" && u->limit_e2 == 15000 && u->sid == 21 && u->seq == 7 &&
              u->ts_ms == 1733047200000);
        CHECK(!parse_group_update(R"({"type":"order_group_updates","sid":21,"seq":8,"msg":{"order_group_id":"og_123"}})"));
    });

    test("a triggered group is kept as a trigger even after a reset; deleted groups are forgotten", [] {
        Journal j;
        Ledger l(j.path);
        AccountState a(l);
        auto msg = [](int seq, const char* type, const char* id, const char* extra = "") {
            return std::string(R"({"type":"order_group_updates","sid":21,"seq":)") + std::to_string(seq) + R"(,"msg":{"event_type":")" +
                   type + R"(","order_group_id":")" + id + R"(")" + extra + R"(,"ts_ms":1}})";
        };
        // Kalshi's "created" can come before the reply to our create: it is logged by ID alone.
        EQ(a.on_message(msg(1, "created", "og-1", R"(,"contracts_limit_fp":"1.00")"), 1), std::string("order group og-1 created, limit 1.00"));
        a.add_group(kOpen, OrderGroup{"og-1", 100, 2, false, {}});
        CHECK(a.group_for(kOpen) && a.group_for(kOpen)->id == "og-1" && !a.group_for(kClosed));
        CHECK(a.triggers().empty());
        EQ(a.on_message(msg(2, "triggered", "og-1"), 2), std::string("order group og-1 for " + kOpen + " triggered"));
        CHECK(a.group_for(kOpen)->triggered);
        EQ(a.triggers().size(), size_t(1));
        a.on_message(msg(3, "reset", "og-1"), 3);
        CHECK(!a.group_for(kOpen)->triggered);
        EQ(a.triggers().size(), size_t(1));   // the trigger still stands until a restart
        // Someone else's group triggering counts too.
        a.on_message(msg(4, "triggered", "og-9"), 4);
        EQ(a.triggers().size(), size_t(2));
        CHECK(a.triggers()[1].find("not the engine's") != std::string::npos);
        a.on_message(msg(5, "limit_updated", "og-1", R"(,"contracts_limit_fp":"2.00")"), 5);
        EQ(a.group_for(kOpen)->limit_e2, int64_t(200));
        a.on_message(msg(6, "deleted", "og-1"), 6);
        CHECK(!a.group_for(kOpen) && a.groups().empty());
        EQ(a.group_updates_seen(), 6);
        CHECK(!a.group_gap());
    });

    test("a gap in order group updates asks for a REST check, which finds a missed trigger", [] {
        Journal j;
        Ledger l(j.path);
        AccountState a(l);
        auto msg = [](int seq, const char* type) {
            return std::string(R"({"type":"order_group_updates","sid":21,"seq":)") + std::to_string(seq) +
                   R"(,"msg":{"event_type":")" + type + R"(","order_group_id":"og-x","ts_ms":1}})";
        };
        a.add_group(kOpen, OrderGroup{"og-1", 100, 2, false, {}});
        a.on_message(msg(1, "created"), 1);
        auto line = a.on_message(msg(4, "created"), 2);
        CHECK(a.group_gap());
        CHECK(line.find("updates 2 to 3 missed") != std::string::npos);
        // A new connection starts its own numbering.
        a.on_disconnect();
        a.on_message(msg(1, "created"), 3);
        // Kalshi says og-1 is triggered; a group missing from Kalshi's list (a lagging read) is kept.
        a.add_group(kClosed, OrderGroup{"og-2", 100, 2, false, {}});
        a.set_groups({OrderGroup{"og-1", 100, 2, true, {}}});
        CHECK(!a.group_gap());
        CHECK(a.group_for(kOpen)->triggered && a.group_for(kClosed));
        EQ(a.triggers().size(), size_t(1));
        CHECK(a.triggers()[0].find("found triggered by the check") != std::string::npos);
        a.set_groups({OrderGroup{"og-1", 100, 2, true, {}}});
        EQ(a.triggers().size(), size_t(1));   // the same trigger counts once
    });

    test("the cash check: fills, settlements and transfers in the window explain the cash, to $0.0001", [] {
        // The fills list in Kalshi's format: E9-M's NO bid (a YES ask) at 89c, and a 1c YES bid with a fee.
        const auto fills = parse_fills_list(R"({"fills":[
            {"action":"sell","book_side":"ask","count_fp":"1.00","created_time":"2026-12-30T18:46:38.238505Z","exchange_index":2,
             "fee_cost":"0.000000","fill_id":"f1","is_taker":false,"no_price_dollars":"0.8900","order_id":"o1","outcome_side":"no",
             "ticker":"KXBTCD-26DEC3014-T48499.99","trade_id":"f1","yes_price_dollars":"0.1100"},
            {"action":"buy","book_side":"bid","count_fp":"3.00","created_time":"2026-12-29T03:41:04Z","exchange_index":2,
             "fee_cost":"0.001400","fill_id":"f2","no_price_dollars":"0.9900","order_id":"o2","outcome_side":"yes",
             "ticker":"KXBTCD-26DEC2823-T51199.99","trade_id":"f2","yes_price_dollars":"0.0100"},
            {"book_side":"bid","count_fp":"1.00","created_time":"2026-12-29T03:41:05Z","exchange_index":0,"fee_cost":"0",
             "fill_id":"f3","no_price_dollars":"0.5000","order_id":"o3","outcome_side":"yes","ticker":"OTHER","yes_price_dollars":"0.5000"}],
            "cursor":""})", nullptr);
        EQ(fills.size(), size_t(3));
        EQ(fills[0].outcome_side, std::string("no"));
        EQ(fills[0].no_price_e4, int64_t(8900));
        EQ(fills[0].exchange_index, int64_t(2));
        EQ(fill_cash_e6(fills[0]), int64_t(-890'000));
        EQ(fills[1].fee_e6, int64_t(1400));
        EQ(fill_cash_e6(fills[1]), int64_t(-30'000 - 1400));
        const auto settled = parse_settlements(R"({"settlements":[{"ticker":"KXBTCD-26DEC3014-T48499.99","event_ticker":"KXBTCD-26DEC3014",
            "market_result":"no","yes_count_fp":"0.00","yes_total_cost_dollars":"0.0000","no_count_fp":"1.00","no_total_cost_dollars":"0.8900",
            "revenue_dollars":"1.0000","fee_cost":"0.0000","settled_time":"2026-12-30T19:02:03Z","exchange_index":2}]})", nullptr);
        const auto moved = parse_transfers(R"({"transfers":[{"amount":"25.0000","created_ts":1798411908,"destination":"event_contract",
            "destination_exchange_shard":2,"source":"event_contract","source_exchange_shard":0,"status":"complete","transfer_id":"t1"},
            {"amount":"5.0000","created_ts":1798411999,"destination":"event_contract","destination_exchange_shard":2,
             "source":"event_contract","source_exchange_shard":0,"status":"failed","transfer_id":"t2"}]})", nullptr);
        EQ(moved.size(), size_t(2));
        EQ(moved[0].created_ms, int64_t(1798411908000));
        EQ(moved[0].amount_e6, int64_t(25'000'000));
        const int64_t now = 1798700000000;
        // From nothing: $25 in, -$0.89 and -$0.0314 out, $1 back
        const int64_t cash = 25'000'000 - 890'000 - 31'400 + 1'000'000;
        CashCheck c = reconcile_cash(CashBase{0, 0}, now, cash, 2, fills, settled, moved, {});
        CHECK(c.ok());
        EQ(c.fills, 2);              // the shard-0 fill is another shard's
        EQ(c.transfers, 1);          // the failed transfer moved nothing
        EQ(c.settlements_e6, int64_t(1'000'000));
        CHECK(reconcile_cash(CashBase{0, 0}, now, cash + 100, 2, fills, settled, moved, {}).ok());     // $0.0001: rounding
        CashCheck off = reconcile_cash(CashBase{0, 0}, now, cash + 101, 2, fills, settled, moved, {});
        CHECK(!off.ok());
        CHECK(off.problems.front().find("unexplained") != std::string::npos);
        // A window after the 89c fill and before its settlement: only the settlement
        const int64_t mid = rfc3339_ms("2026-12-30T18:50:00Z");
        CashCheck w = reconcile_cash(CashBase{mid, 24'078'600}, now, 25'078'600, 2, fills, settled, moved, {});
        CHECK(w.ok());
        EQ(w.fills, 0);
        EQ(w.settlements, 1);
        // The journal's result must match the settlement: +$0.11
        Results results;
        results["KXBTCD-26DEC3014"]["e9m"] = EventResult{0, 110'000, ""};
        CHECK(reconcile_cash(CashBase{mid, 24'078'600}, now, 25'078'600, 2, fills, settled, moved, results).ok());
        results["KXBTCD-26DEC3014"]["e9m"].pnl_e6 = 120'000;
        CashCheck bad = reconcile_cash(CashBase{mid, 24'078'600}, now, 25'078'600, 2, fills, settled, moved, results);
        CHECK(!bad.ok());
        CHECK(bad.problems.front().find("the journal's result is +$0.12, Kalshi's settlements made +$0.11") != std::string::npos);
        // Two strategies on the event: their results together must match it
        results["KXBTCD-26DEC3014"]["e9m"].pnl_e6 = 200'000;
        results["KXBTCD-26DEC3014"]["e10m"] = EventResult{0, -90'000, ""};
        CHECK(reconcile_cash(CashBase{mid, 24'078'600}, now, 25'078'600, 2, fills, settled, moved, results).ok());
        EQ(dollars4(-890'000), std::string("-$0.8900"));
        EQ(dollars4(26'281'400), std::string("$26.2814"));
        auto b = parse_shard_balance_e6(R"({"balance":10128,"balance_breakdown":[{"balance":"75.0000","exchange_index":0},
            {"balance":"26.2814","exchange_index":2}]})", 2);
        EQ(b, std::optional<int64_t>(26'281'400));
    });

    test("cash readings go in the journal and the latest per shard is replayed", [] {
        Journal j;
        {
            Ledger l(j.path);
            CHECK(!l.cash_base(2));
            l.cash(2, 1000, 26'000'000, "first reading", 1);
            l.cash(2, 5000, 26'281'400, "explained", 2);
            l.cash(0, 6000, 75'000'000, "first reading", 3);
        }
        Ledger again(j.path);
        EQ(again.cash_base(2), (std::optional<std::pair<int64_t, int64_t>>(std::make_pair(int64_t(5000), int64_t(26'281'400)))));
        EQ(again.cash_base(0)->second, int64_t(75'000'000));
    });

    std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
