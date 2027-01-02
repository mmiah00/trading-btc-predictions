#include "kalshi_json.hpp"
#include "money.hpp"
#include <cmath>
#include <cstdio>
#include <simdjson.h>

namespace dom = simdjson::dom;

std::string json_quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + '"';
}

std::string create_order_body(const Intent& i, const std::string& order_group_id) {
    std::string b = "{\"ticker\":" + json_quote(i.ticker) + ",\"side\":\"" + api_side(i.side) + "\",\"count\":\"" +
                    money::count_str(i.count_e2) + "\",\"price\":\"" + money::price_str(yes_price_e4(i)) + "\"";
    if (i.rest) {
        b += ",\"time_in_force\":\"good_till_canceled\",\"post_only\":true";
        if (i.expire_s) b += ",\"expiration_time\":" + std::to_string(i.expire_s);
    } else {
        b += ",\"time_in_force\":\"immediate_or_cancel\"";
    }
    b += ",\"self_trade_prevention_type\":\"taker_at_cross\",\"client_order_id\":" + json_quote(i.client_id) + ",\"cancel_order_on_pause\":true";
    if (!order_group_id.empty()) b += ",\"order_group_id\":" + json_quote(order_group_id);
    return b + "}";
}

static dom::parser& parser() {
    thread_local dom::parser p;
    return p;
}
static bool parse(const std::string& body, dom::element& doc) { return !parser().parse(body).get(doc); }
static std::string text(dom::element e, const char* key) {
    std::string_view v;
    return e[key].get_string().get(v) ? std::string() : std::string(v);
}
static int64_t whole(dom::element e, const char* key) {
    int64_t v = 0;
    if (!e[key].get_int64().get(v)) return v;
    double d = 0;
    return e[key].get_double().get(d) ? 0 : int64_t(std::llround(d));
}
// A fixed-point string, or a plain number, in units of 10^-decimals.
static int64_t fixed(dom::element e, const char* key, int decimals) {
    std::string_view v;
    if (!e[key].get_string().get(v)) return money::parse(v, decimals).value_or(0);
    double d = 0;
    if (!e[key].get_double().get(d)) return int64_t(std::llround(d * std::pow(10.0, decimals)));
    return 0;
}

static std::string error_code(const std::string& body) {
    dom::element doc;
    if (body.empty() || !parse(body, doc)) return "";
    dom::element err;
    if (!doc["error"].get(err)) return text(err, "code");
    return text(doc, "code");
}

static Reply classify_kind(int st, const std::string& body);

static std::string error_detail(const std::string& body) {
    dom::element doc, err;
    if (body.empty() || !parse(body, doc) || doc["error"].get(err)) return "";
    return text(err, "details");
}

Reply classify(int st, const std::string& body) {
    Reply r = classify_kind(st, body);
    if (r.kind != Reply::Accepted) r.detail = error_detail(body);
    return r;
}

static Reply classify_kind(int st, const std::string& body) {
    if (st == 200 || st == 201) return {Reply::Accepted, "", ""};
    std::string code = error_code(body);
    if (st == 0 || st == 408 || st >= 500) return {Reply::Unknown, code, ""};   // it may have been placed
    if (st == 429) return {Reply::RateLimited, code, ""};
    if (code == "trading_is_paused" || code == "exchange_is_paused") return {Reply::Paused, code, ""};
    if (code == "order_in_progress" || code == "order_already_exists") return {Reply::Unknown, code, ""};   // it exists: look it up
    return {Reply::Rejected, code, ""};
}

std::string amend_expiry_body(const Order& o, int64_t expire_s) {
    return "{\"ticker\":" + json_quote(o.intent.ticker) + ",\"side\":\"" + api_side(o.intent.side) + "\",\"price\":\"" +
           money::price_str(yes_price_e4(o.intent)) + "\",\"count\":\"" + money::count_str(o.filled_e2 + o.remaining_e2) +
           "\",\"expiration_time\":" + std::to_string(expire_s) + ",\"client_order_id\":" + json_quote(o.intent.client_id) + "}";
}

std::optional<Amended> parse_amended(const std::string& body) {
    dom::element doc;
    if (!parse(body, doc)) return std::nullopt;
    Amended a{text(doc, "order_id"), whole(doc, "ts_ms")};
    if (a.order_id.empty()) return std::nullopt;
    return a;
}

std::string reply_code(const std::string& body) { return error_code(body); }

std::optional<bool> parse_trading_active(const std::string& body) {
    dom::element doc;
    bool exchange = false, trading = false;
    if (!parse(body, doc) || doc["exchange_active"].get_bool().get(exchange) || doc["trading_active"].get_bool().get(trading))
        return std::nullopt;
    return exchange && trading;
}

std::optional<Created> parse_created(const std::string& body) {
    dom::element doc;
    if (!parse(body, doc)) return std::nullopt;
    Created c{text(doc, "order_id"), text(doc, "client_order_id"), fixed(doc, "fill_count", 2), fixed(doc, "remaining_count", 2)};
    if (c.order_id.empty()) return std::nullopt;
    return c;
}

static OrderUpdate order_fields(dom::element m) {
    OrderUpdate u{text(m, "order_id"), text(m, "client_order_id"), text(m, "ticker"), text(m, "status"),
                  fixed(m, "fill_count_fp", 2), fixed(m, "remaining_count_fp", 2), whole(m, "last_updated_ts_ms")};
    if (!u.kalshi_ms) u.kalshi_ms = rfc3339_ms(text(m, "last_update_time"));
    return u;
}

std::optional<OrderUpdate> parse_user_order(const std::string& msg) {
    dom::element doc, m;
    if (!parse(msg, doc) || text(doc, "type") != "user_order" || doc["msg"].get(m)) return std::nullopt;
    OrderUpdate u = order_fields(m);
    if (u.order_id.empty()) return std::nullopt;
    return u;
}

std::vector<OrderUpdate> parse_orders_list(const std::string& body, std::string* cursor) {
    std::vector<OrderUpdate> out;
    dom::element doc;
    dom::array orders;
    if (cursor) cursor->clear();
    if (!parse(body, doc) || doc["orders"].get(orders)) return out;
    for (dom::element o : orders) out.push_back(order_fields(o));
    if (cursor) *cursor = text(doc, "cursor");
    return out;
}

std::optional<FillUpdate> parse_fill(const std::string& msg) {
    dom::element doc, m;
    if (!parse(msg, doc) || text(doc, "type") != "fill" || doc["msg"].get(m)) return std::nullopt;
    FillUpdate f{text(m, "trade_id"), text(m, "order_id"), text(m, "client_order_id"), text(m, "market_ticker"), text(m, "book_side"),
                 fixed(m, "count_fp", 2), fixed(m, "yes_price_dollars", 4), fixed(m, "fee_cost", 4), whole(m, "ts_ms"),
                 "", 0, 0, -1};
    if (f.trade_id.empty() || f.order_id.empty()) return std::nullopt;
    return f;
}

std::optional<PositionUpdate> parse_market_position(const std::string& msg) {
    dom::element doc, m;
    if (!parse(msg, doc) || text(doc, "type") != "market_position" || doc["msg"].get(m)) return std::nullopt;
    PositionUpdate p{text(m, "market_ticker"), fixed(m, "position_fp", 2), fixed(m, "position_cost_dollars", 6),
                     fixed(m, "realized_pnl_dollars", 6), fixed(m, "fees_paid_dollars", 6)};
    if (p.ticker.empty() || !money::count_e2(text(m, "position_fp"))) return std::nullopt;
    return p;
}

std::vector<PositionUpdate> parse_positions(const std::string& body, std::string* cursor) {
    std::vector<PositionUpdate> out;
    dom::element doc;
    dom::array a;
    if (cursor) cursor->clear();
    if (!parse(body, doc) || doc["market_positions"].get_array().get(a)) return out;
    for (dom::element m : a) {
        PositionUpdate p{text(m, "ticker"), fixed(m, "position_fp", 2), fixed(m, "market_exposure_dollars", 6),
                         fixed(m, "realized_pnl_dollars", 6), fixed(m, "fees_paid_dollars", 6)};
        if (!p.ticker.empty()) out.push_back(p);
    }
    if (cursor) *cursor = text(doc, "cursor");
    return out;
}

std::vector<Quote> parse_markets(const std::string& body, std::string* cursor) {
    std::vector<Quote> out;
    dom::element doc;
    if (cursor) cursor->clear();
    if (!parse(body, doc)) return out;
    if (cursor) *cursor = text(doc, "cursor");
    dom::array a;
    if (doc["markets"].get_array().get(a)) return out;
    for (dom::element m : a) {
        Quote q;
        q.ticker = text(m, "ticker");
        q.event = text(m, "event_ticker");
        q.status = text(m, "status");
        double k = 0;
        if (!m["floor_strike"].get_double().get(k)) q.strike = k;
        q.close_ms = rfc3339_ms(text(m, "close_time"));
        q.yes_bid_e4 = fixed(m, "yes_bid_dollars", 4);
        q.yes_ask_e4 = fixed(m, "yes_ask_dollars", 4);
        q.bid_e2 = fixed(m, "yes_bid_size_fp", 2);
        q.ask_e2 = fixed(m, "yes_ask_size_fp", 2);
        int64_t x = 0;
        if (!m["exchange_index"].get_int64().get(x)) q.exchange_index = x;
        out.push_back(std::move(q));
    }
    return out;
}

std::optional<int64_t> parse_balance(const std::string& body) {
    dom::element doc;
    int64_t v = 0;
    if (!parse(body, doc) || doc["balance"].get_int64().get(v)) return std::nullopt;
    return v;
}

std::optional<int64_t> parse_shard_balance(const std::string& body, int64_t exchange_index) {
    dom::element doc;
    dom::array a;
    if (!parse(body, doc) || doc["balance_breakdown"].get_array().get(a)) return std::nullopt;
    for (dom::element b : a) {
        int64_t x = -1;
        std::string_view v;
        if (b["exchange_index"].get_int64().get(x) || x != exchange_index || b["balance"].get_string().get(v)) continue;
        auto d = money::parse(v, 6);   // e.g. "24.9793": fees are charged in fractions of a cent
        if (!d || *d < 0) return std::nullopt;
        return *d / 10000;             // whole cents, rounded down: never more cash than there is
    }
    return std::nullopt;
}

std::string transfer_body(int64_t from_shard, int64_t to_shard, int64_t cents, const std::string& transfer_id) {
    return "{\"source\":\"event_contract\",\"destination\":\"event_contract\",\"amount\":" + std::to_string(cents * 100) +
           ",\"source_exchange_shard\":" + std::to_string(from_shard) + ",\"destination_exchange_shard\":" + std::to_string(to_shard) +
           ",\"source_subaccount\":0,\"destination_subaccount\":0,\"client_transfer_id\":" + json_quote(transfer_id) + "}";
}

std::string order_group_body(int64_t contracts, int64_t exchange_index) {
    return "{\"contracts_limit\":" + std::to_string(contracts) + ",\"exchange_index\":" + std::to_string(exchange_index) + "}";
}

std::string parse_order_group_created(const std::string& body) {
    dom::element doc;
    return parse(body, doc) ? text(doc, "order_group_id") : "";
}

static OrderGroup group_fields(dom::element g, const std::string& id) {
    OrderGroup out;
    out.id = id.empty() ? text(g, "id") : id;
    out.limit_e2 = fixed(g, "contracts_limit_fp", 2);
    out.exchange_index = whole(g, "exchange_index");
    bool b = false;
    if (!g["is_auto_cancel_enabled"].get_bool().get(b)) out.triggered = b;
    dom::array a;
    if (!g["orders"].get_array().get(a))
        for (dom::element o : a) {
            std::string_view v;
            if (!o.get_string().get(v)) out.orders.emplace_back(v);
        }
    return out;
}

std::vector<OrderGroup> parse_order_groups(const std::string& body) {
    std::vector<OrderGroup> out;
    dom::element doc;
    dom::array a;
    if (!parse(body, doc) || doc["order_groups"].get_array().get(a)) return out;
    for (dom::element g : a)
        if (auto x = group_fields(g, ""); !x.id.empty()) out.push_back(std::move(x));
    return out;
}

std::optional<OrderGroup> parse_order_group(const std::string& body, const std::string& id) {
    dom::element doc;
    bool b = false;
    if (!parse(body, doc) || doc["is_auto_cancel_enabled"].get_bool().get(b)) return std::nullopt;
    return group_fields(doc, id);
}

std::optional<GroupUpdate> parse_group_update(const std::string& msg) {
    dom::element doc, m;
    if (!parse(msg, doc) || text(doc, "type") != "order_group_updates" || doc["msg"].get(m)) return std::nullopt;
    GroupUpdate u{text(m, "event_type"), text(m, "order_group_id"), fixed(m, "contracts_limit_fp", 2), whole(m, "ts_ms"),
                  whole(doc, "sid"), whole(doc, "seq")};
    if (u.event_type.empty() || u.id.empty()) return std::nullopt;
    return u;
}

std::optional<OrderUpdate> parse_order(const std::string& body) {
    dom::element doc, m;
    if (!parse(body, doc) || doc["order"].get(m)) return std::nullopt;
    OrderUpdate u = order_fields(m);
    if (u.order_id.empty()) return std::nullopt;
    return u;
}

std::vector<FillUpdate> parse_fills_list(const std::string& body, std::string* cursor) {
    std::vector<FillUpdate> out;
    dom::element doc;
    dom::array fills;
    if (cursor) cursor->clear();
    if (!parse(body, doc) || doc["fills"].get(fills)) return out;
    for (dom::element m : fills) {
        FillUpdate f{text(m, "trade_id"), text(m, "order_id"), text(m, "client_order_id"), text(m, "ticker"), text(m, "book_side"),
                     fixed(m, "count_fp", 2), fixed(m, "yes_price_dollars", 4), fixed(m, "fee_cost", 4), whole(m, "ts_ms"),
                 "", 0, 0, -1};
        if (f.trade_id.empty()) f.trade_id = text(m, "fill_id");
        if (f.ticker.empty()) f.ticker = text(m, "market_ticker");
        if (!f.ts_ms) f.ts_ms = rfc3339_ms(text(m, "created_time"));
        f.outcome_side = text(m, "outcome_side");
        if (f.outcome_side.empty()) f.outcome_side = text(m, "side");
        f.no_price_e4 = fixed(m, "no_price_dollars", 4);
        f.fee_e6 = fixed(m, "fee_cost", 6);
        if (int64_t x = 0; !m["exchange_index"].get_int64().get(x)) f.exchange_index = x;
        if (!f.trade_id.empty() && !f.order_id.empty()) out.push_back(std::move(f));
    }
    if (cursor) *cursor = text(doc, "cursor");
    return out;
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 719468;
}

int64_t rfc3339_ms(const std::string& s) {
    int y, mo, d, h, mi, sec;
    if (s.size() < 20 || std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec) != 6) return 0;
    size_t i = 19;
    int64_t ms = 0;
    if (i < s.size() && s[i] == '.') {
        int digits = 0;
        for (++i; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) if (digits++ < 3) ms = ms * 10 + (s[i] - '0');
        for (; digits < 3; ++digits) ms *= 10;
    }
    int64_t offset = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        int oh = 0, om = 0;
        if (std::sscanf(s.c_str() + i + 1, "%2d:%2d", &oh, &om) != 2) return 0;
        offset = (s[i] == '+' ? 1 : -1) * (oh * 3600 + om * 60);
    } else if (i >= s.size() || s[i] != 'Z') {
        return 0;
    }
    int64_t t = days_from_civil(y, unsigned(mo), unsigned(d)) * 86400 + h * 3600 + mi * 60 + sec - offset;
    return t * 1000 + ms;
}

std::optional<MarketResult> parse_market_result(const std::string& body) {
    dom::element doc, m;
    if (!parse(body, doc) || doc["market"].get(m)) return std::nullopt;
    MarketResult r{text(m, "ticker"), text(m, "status"), text(m, "result")};
    if (r.status.empty()) return std::nullopt;
    return r;
}

std::optional<bool> yes_won(const MarketResult& m) {
    if (m.status != "determined" && m.status != "amended" && m.status != "finalized") return std::nullopt;
    if (m.result == "yes") return true;
    if (m.result == "no") return false;
    return std::nullopt;
}

std::vector<Settlement> parse_settlements(const std::string& body, std::string* cursor) {
    std::vector<Settlement> out;
    dom::element doc;
    dom::array a;
    if (cursor) cursor->clear();
    if (!parse(body, doc) || doc["settlements"].get_array().get(a)) return out;
    for (dom::element m : a) {
        Settlement st;
        st.ticker = text(m, "ticker");
        st.event = text(m, "event_ticker");
        st.result = text(m, "market_result");
        st.yes_e2 = fixed(m, "yes_count_fp", 2);
        st.no_e2 = fixed(m, "no_count_fp", 2);
        st.yes_cost_e6 = fixed(m, "yes_total_cost_dollars", 6);
        st.no_cost_e6 = fixed(m, "no_total_cost_dollars", 6);
        st.revenue_e6 = fixed(m, "revenue_dollars", 6);
        st.fee_e6 = fixed(m, "fee_cost", 6);
        st.settled_ms = rfc3339_ms(text(m, "settled_time"));
        if (int64_t x = 0; !m["exchange_index"].get_int64().get(x)) st.exchange_index = x;
        if (!st.ticker.empty()) out.push_back(st);
    }
    if (cursor) *cursor = text(doc, "cursor");
    return out;
}

std::vector<Transfer> parse_transfers(const std::string& body, std::string* cursor) {
    std::vector<Transfer> out;
    dom::element doc;
    dom::array a;
    if (cursor) cursor->clear();
    if (!parse(body, doc) || doc["transfers"].get_array().get(a)) return out;
    for (dom::element m : a) {
        Transfer t;
        t.id = text(m, "transfer_id");
        t.source = text(m, "source");
        t.destination = text(m, "destination");
        t.status = text(m, "status");
        if (int64_t x = 0; !m["source_exchange_shard"].get_int64().get(x)) t.from_shard = x;
        if (int64_t x = 0; !m["destination_exchange_shard"].get_int64().get(x)) t.to_shard = x;
        t.amount_e6 = fixed(m, "amount", 6);
        t.created_ms = whole(m, "created_ts") * 1000;
        if (!t.id.empty()) out.push_back(t);
    }
    if (cursor) *cursor = text(doc, "cursor");
    return out;
}

std::optional<int64_t> parse_shard_balance_e6(const std::string& body, int64_t exchange_index) {
    dom::element doc;
    dom::array a;
    if (!parse(body, doc) || doc["balance_breakdown"].get_array().get(a)) return std::nullopt;
    for (dom::element b : a) {
        int64_t x = -1;
        std::string_view v;
        if (b["exchange_index"].get_int64().get(x) || x != exchange_index || b["balance"].get_string().get(v)) continue;
        return money::parse(v, 6);
    }
    return std::nullopt;
}

std::vector<ApiKey> parse_api_keys(const std::string& body) {
    std::vector<ApiKey> out;
    dom::element doc;
    dom::array a;
    if (!parse(body, doc) || doc["api_keys"].get_array().get(a)) return out;
    for (dom::element k : a) {
        ApiKey x{text(k, "api_key_id"), text(k, "name"), text(k, "key_type"), {}};
        dom::array sc;
        if (!k["scopes"].get_array().get(sc))
            for (dom::element e : sc) {
                std::string_view v;
                if (!e.get_string().get(v)) x.scopes.emplace_back(v);
            }
        if (!x.id.empty()) out.push_back(std::move(x));
    }
    return out;
}

std::string trading_key_problem(const ApiKey& k) {
    bool read = false, trade = false, full = false;
    std::string extra;
    for (const auto& s : k.scopes) {
        if (s == "read") read = true;
        else if (s == "write::trade") trade = true;
        else if (s == "write" || s.starts_with("write::")) {
            full = full || s == "write";
            extra += (extra.empty() ? "" : ", ") + s;
        }
    }
    if (!extra.empty())
        return "the key also has " + extra + (full ? " (full write access: it can move money between shards and make keys)" : "") +
               "; make one with only read and write::trade";
    if (!read) return "the key can't read the account (no read permission); make one with read and write::trade";
    if (!trade) return "the key can't place orders (no write::trade permission); make one with read and write::trade";
    return "";
}

std::string api_key_body(const std::string& name, const std::string& public_key_pem, const std::vector<std::string>& scopes) {
    std::string b = "{\"name\":" + json_quote(name) + ",\"public_key\":" + json_quote(public_key_pem) + ",\"scopes\":[";
    for (size_t k = 0; k < scopes.size(); ++k) b += (k ? "," : "") + json_quote(scopes[k]);
    return b + "]}";
}

std::string parse_api_key_created(const std::string& body) {
    dom::element doc;
    return parse(body, doc) ? text(doc, "api_key_id") : "";
}
