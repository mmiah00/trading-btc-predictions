#include "kalshi_book.hpp"
#include "money.hpp"
#include <simdjson.h>
#include <algorithm>
#include <ctime>

namespace dom = simdjson::dom;

namespace {
dom::parser& parser() {
    static dom::parser p;
    return p;
}

// "2026-12-27T20:00:00Z", or with fractional seconds; -1 if it isn't that form.
int64_t iso_ms(std::string_view s) {
    if (s.size() < 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s.back() != 'Z') return -1;
    auto num = [&](size_t at, size_t n) {
        int v = 0;
        for (size_t i = at; i < at + n; ++i) {
            if (s[i] < '0' || s[i] > '9') return -1;
            v = v * 10 + (s[i] - '0');
        }
        return v;
    };
    std::tm t{};
    t.tm_year = num(0, 4) - 1900;
    t.tm_mon = num(5, 2) - 1;
    t.tm_mday = num(8, 2);
    t.tm_hour = num(11, 2);
    t.tm_min = num(14, 2);
    t.tm_sec = num(17, 2);
    if (t.tm_year < 0 || t.tm_mon < 0 || t.tm_mday < 0 || t.tm_hour < 0 || t.tm_min < 0 || t.tm_sec < 0) return -1;
    return int64_t(timegm(&t)) * 1000;
}

// A side of a snapshot, [["0.0100","1234.00"], ...], into price -> size. False if malformed.
bool levels(dom::element side, std::map<int64_t, int64_t>& out) {
    dom::array a;
    if (side.get_array().get(a)) return false;
    for (dom::element level : a) {
        dom::array pq;
        std::string_view p, q;
        if (level.get_array().get(pq) || pq.size() != 2 || pq.at(0).get_string().get(p) || pq.at(1).get_string().get(q)) return false;
        auto price = money::price_e4(p);
        auto size = money::count_e2(q);
        if (!price || !size || *price <= 0 || *price >= 10000 || *size < 0) return false;
        if (*size > 0) out[*price] += *size;
    }
    return true;
}
}  // namespace

std::optional<Depth> parse_rest_book(std::string_view body) {
    dom::element doc, book, side;
    if (parser().parse(body.data(), body.size()).get(doc) || doc["orderbook_fp"].get(book)) return std::nullopt;
    Depth d;
    // A side that isn't there is empty; one that is there must be readable (an empty side may also be null).
    for (auto [name, out] : {std::pair{"yes_dollars", &d.yes}, std::pair{"no_dollars", &d.no}})
        if (!book[name].get(side) && !side.is_null() && !levels(side, *out)) return std::nullopt;
    return d;
}

void KalshiBooks::market_list(std::string_view line) {
    dom::element doc;
    dom::array list;
    if (parser().parse(line.data(), line.size()).get(doc) || doc["d"]["markets"].get_array().get(list)) return;
    for (dom::element m : list) {
        std::string_view ticker, event, status, type, open, close;
        double strike = 0;
        if (m["ticker"].get_string().get(ticker) || m["event_ticker"].get_string().get(event) || m["status"].get_string().get(status) ||
            m["strike_type"].get_string().get(type) || m["floor_strike"].get_double().get(strike) ||
            m["open_time"].get_string().get(open) || m["close_time"].get_string().get(close))
            continue;
        if (type != "greater" || !(strike > 0)) continue;  // KXBTCD: YES above the floor strike
        MarketInfo info;
        info.ticker = ticker;
        info.event = event;
        info.status = status;
        info.strike = strike;
        info.open_ms = iso_ms(open);
        info.close_ms = iso_ms(close);
        if (info.open_ms < 0 || info.close_ms <= 0) continue;
        markets_[info.ticker] = std::move(info);
    }
}

void KalshiBooks::distrust_all() {
    for (auto& [ticker, b] : books_) b.trusted = false;
}

void KalshiBooks::lost() {
    ++gaps_;
    distrust_all();
}

void KalshiBooks::forget(int64_t closed_before_ms) {
    for (auto it = markets_.begin(); it != markets_.end();) {
        if (it->second.close_ms < closed_before_ms) {
            books_.erase(it->first);
            it = markets_.erase(it);
        } else {
            ++it;
        }
    }
}

bool recorder_book_gap(std::string_view line) {
    dom::element doc;
    std::string_view kind, feed, channel;
    if (parser().parse(line.data(), line.size()).get(doc) || doc["d"]["kind"].get_string().get(kind) || kind != "gap") return false;
    if (doc["d"]["feed"].get_string().get(feed) || feed != "kalshi_markets") return false;
    return !doc["d"]["detail"]["channel"].get_string().get(channel) && channel == "orderbook_delta";
}

void KalshiBooks::book(std::string_view line) {
    dom::element doc;
    if (parser().parse(line.data(), line.size()).get(doc)) return;
    int64_t recv = 0, conn = 0, sid = -1, seq = -1, clock = 0;
    std::string_view type, ticker;
    dom::element msg;
    if (doc["r"].get_int64().get(recv) || doc["c"].get_int64().get(conn) || doc["d"]["type"].get_string().get(type) ||
        doc["d"]["msg"].get(msg) || msg["market_ticker"].get_string().get(ticker) || msg["clock"].get_int64().get(clock))
        return;
    if (type != "orderbook_snapshot" && type != "orderbook_delta") return;
    last_ns_ = std::max(last_ns_, recv);
    if (conn != conn_) {  // a new connection: nothing from the old one holds
        conn_ = conn;
        books_.clear();
        seq_.clear();
    }
    if (!doc["d"]["sid"].get_int64().get(sid) && !doc["d"]["seq"].get_int64().get(seq)) {
        auto [it, fresh] = seq_.try_emplace(sid, seq);
        if (!fresh) {
            if (seq != it->second + 1) {
                ++jumps_;
                if (check_sequence_) lost();  // every book may be wrong until its next snapshot
            }
            it->second = seq;
        }
    }
    Book& b = books_[std::string(ticker)];
    if (type == "orderbook_snapshot") {
        Book fresh;
        fresh.snapshot_clock = clock;
        dom::element side;
        // A side that isn't there is empty; one that is there must be readable.
        const bool ok = (msg["yes_dollars_fp"].get(side) || levels(side, fresh.yes)) &&
                        (msg["no_dollars_fp"].get(side) || levels(side, fresh.no));
        fresh.trusted = ok;
        b = std::move(fresh);
        if (!ok) ++gaps_;
        return;
    }
    if (!b.trusted || clock <= b.snapshot_clock) return;  // changes the snapshot already includes are skipped
    std::string_view price_s, delta_s, side_s;
    if (msg["price_dollars"].get_string().get(price_s) || msg["delta_fp"].get_string().get(delta_s) || msg["side"].get_string().get(side_s)) {
        b.trusted = false;
        ++gaps_;
        return;
    }
    auto price = money::price_e4(price_s);
    auto delta = money::count_e2(delta_s);
    if (!price || !delta || (side_s != "yes" && side_s != "no")) {
        b.trusted = false;
        ++gaps_;
        return;
    }
    auto& side_levels = side_s == "yes" ? b.yes : b.no;
    const int64_t size = side_levels[*price] + *delta;
    if (size < 0) {  // the book and Kalshi disagree
        b.trusted = false;
        ++gaps_;
        return;
    }
    if (size == 0) side_levels.erase(*price);
    else side_levels[*price] = size;
}

std::vector<const MarketInfo*> KalshiBooks::event_markets(int64_t close_ms) const {
    std::vector<const MarketInfo*> out;
    for (auto& [ticker, m] : markets_)
        if (m.close_ms == close_ms) out.push_back(&m);
    std::sort(out.begin(), out.end(), [](auto* a, auto* b) { return a->strike < b->strike; });
    return out;
}

const MarketInfo* KalshiBooks::market(const std::string& ticker) const {
    auto it = markets_.find(ticker);
    return it == markets_.end() ? nullptr : &it->second;
}

std::optional<Depth> KalshiBooks::depth(const std::string& ticker) const {
    auto it = books_.find(ticker);
    if (it == books_.end() || !it->second.trusted) return std::nullopt;
    return Depth{it->second.yes, it->second.no};
}

std::optional<int64_t> KalshiBooks::level(const std::string& ticker, bool yes, int64_t price_e4) const {
    auto it = books_.find(ticker);
    if (it == books_.end() || !it->second.trusted) return std::nullopt;
    const auto& side = yes ? it->second.yes : it->second.no;
    auto l = side.find(price_e4);
    return l == side.end() ? 0 : l->second;
}

std::optional<BookQuote> KalshiBooks::quote(const std::string& ticker) const {
    auto it = books_.find(ticker);
    if (it == books_.end() || !it->second.trusted) return std::nullopt;
    BookQuote q;
    if (!it->second.yes.empty()) {
        auto best = std::prev(it->second.yes.end());
        q.bid_e4 = best->first;
        q.bid_size_e2 = best->second;
    }
    if (!it->second.no.empty()) {
        auto best = std::prev(it->second.no.end());
        q.ask_e4 = 10000 - best->first;
        q.ask_size_e2 = best->second;
    }
    return q;
}
