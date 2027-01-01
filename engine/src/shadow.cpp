#include "shadow.hpp"
#include "money.hpp"
#include <simdjson.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dom = simdjson::dom;

namespace {
dom::parser& parser() {
    static dom::parser p;
    return p;
}

constexpr int64_t kAfterS[3] = {10, 60, 300};

Mark mark(const Snapshot& s, const std::string& ticker) {
    Mark m;
    for (const StrikeValue& v : s.strikes) {
        if (!v.market || v.market->ticker != ticker) continue;
        m.p1 = v.p1;
        if (v.quote) m.bid_e4 = v.quote->bid_e4, m.ask_e4 = v.quote->ask_e4;
        break;
    }
    if (s.center) m.center = *s.center;
    m.set = true;
    return m;
}

std::string num(double v, const char* fmt = "%.6g") {
    if (!std::isfinite(v)) return "NA";
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}
std::string cents(int64_t e4) { return e4 < 0 ? "NA" : num(double(e4) / 100, "%.2f"); }
std::string contracts(int64_t e2) { return num(double(e2) / 100, "%.2f"); }
std::string ms(int64_t t) { return t < 0 || t == std::numeric_limits<int64_t>::max() ? "NA" : std::to_string(t); }
}  // namespace

std::optional<Trade> parse_trade(std::string_view line) {
    dom::element doc, msg;
    std::string_view type, ticker, price, count, side;
    if (parser().parse(line.data(), line.size()).get(doc) || doc["d"]["type"].get_string().get(type) || type != "trade" ||
        doc["d"]["msg"].get(msg) || msg["market_ticker"].get_string().get(ticker) ||
        msg["yes_price_dollars"].get_string().get(price) || msg["count_fp"].get_string().get(count) ||
        msg["taker_side"].get_string().get(side))
        return std::nullopt;
    Trade t;
    int64_t ts = 0;
    if (!msg["ts_ms"].get_int64().get(ts)) t.ts_ms = ts;
    else if (!msg["ts"].get_int64().get(ts)) t.ts_ms = ts * 1000;
    else return std::nullopt;
    auto p = money::price_e4(price);
    auto c = money::count_e2(count);
    if (!p || !c || *p <= 0 || *p >= 10000 || *c <= 0 || (side != "yes" && side != "no")) return std::nullopt;
    t.ticker = ticker;
    t.yes_e4 = *p;
    t.count_e2 = *c;
    t.taker_yes = side == "yes";
    return t;
}

std::optional<std::pair<std::string, bool>> parse_result(std::string_view line) {
    dom::element doc, msg;
    std::string_view type, kind, ticker, result;
    if (parser().parse(line.data(), line.size()).get(doc) || doc["d"]["type"].get_string().get(type) ||
        type != "market_lifecycle_v2" || doc["d"]["msg"].get(msg) || msg["event_type"].get_string().get(kind) ||
        kind != "determined" || msg["market_ticker"].get_string().get(ticker) || msg["result"].get_string().get(result) ||
        (result != "yes" && result != "no"))
        return std::nullopt;
    return std::make_pair(std::string(ticker), result == "yes");
}

const char* model_name(FillModel m) { return m == FillModel::generous ? "generous" : "strict"; }

ShadowQuoter::ShadowQuoter(FillModel model, const ShadowSettings& settings, int64_t settles_ms)
    : model_(model), set_(settings) {
    summary_.settles_ms = settles_ms;
}

ShadowOrder* ShadowQuoter::filled() { return filled_ < 0 ? nullptr : &orders_[size_t(filled_)]; }

void ShadowQuoter::trade(const Trade& t) {
    if (!live_ || filled_ >= 0 || t.ticker != live_->ticker) return;
    ShadowOrder& o = *live_;
    const bool ask = o.side == Buy::No;   // takers buying YES fill a YES ask; takers selling it fill a YES bid
    if (t.taker_yes != ask) return;
    if (t.ts_ms < o.live_ms || t.ts_ms >= o.dead_ms || (ask ? t.yes_e4 < o.price_e4 : t.yes_e4 > o.price_e4)) return;
    const bool through = ask ? t.yes_e4 > o.price_e4 : t.yes_e4 < o.price_e4;
    if (through) ++o.trades_through;
    else ++o.trades_at, o.volume_at_e2 += t.count_e2;
    const bool fills = through || model_ == FillModel::generous || o.volume_at_e2 > o.ahead_e2;
    trades_.push_back({o.id, t, through, o.volume_at_e2, fills});
    if (!fills) return;
    o.fill_ms = t.ts_ms;
    o.before_fill = last_;
    summary_.fill_ms = t.ts_ms;
    orders_.push_back(std::move(o));
    live_.reset();
    filled_ = int(orders_.size()) - 1;
}

std::set<std::string> ShadowQuoter::held() const {
    std::set<std::string> out;
    if (live_) out.insert(live_->ticker);
    if (filled_ >= 0) out.insert(orders_[size_t(filled_)].ticker);
    return out;
}

void ShadowQuoter::tick(const Snapshot& s, const std::set<std::string>* taken) {
    if (s.settles_ms != summary_.settles_ms) return;
    const int64_t now = s.at_ms;
    if (summary_.event.empty()) summary_.event = s.event;

    if (ShadowOrder* f = filled()) {
        if (!f->after_fill.set && now >= f->fill_ms) f->after_fill = mark(s, f->ticker);
        for (int h = 0; h < 3; ++h)
            if (!f->after[h].set && now >= f->fill_ms + kAfterS[h] * 1000) f->after[h] = mark(s, f->ticker);
    }
    // A canceled order is finished once its cancel has landed and every trade from before then has arrived.
    if (live_ && live_->cancel_ms >= 0 && now >= live_->dead_ms + int64_t(set_.trade_wait_s * 1000)) {
        orders_.push_back(std::move(*live_));
        live_.reset();
    }
    if (live_) last_ = mark(s, live_->ticker);

    const std::string blocked = quote_blocked(s, set_.rule);
    const int64_t left = s.settles_ms - now;
    const bool in_window = left > 0 && left <= set_.rule.window_ms;
    if (in_window) ++summary_.ticks_window;
    if (blocked.empty()) ++summary_.ticks_open;
    else if (in_window) ++summary_.blocked[blocked];
    if (filled_ >= 0) return;

    const double delay = data_delay_s(s, set_.tick_s);
    if (live_ && live_->cancel_ms < 0) {
        std::string why = cancel_reason(s, live_->ticker, live_->side, live_->price_e4, delay, set_.rule);
        if (why.empty() && taken && taken->count(live_->ticker)) why = "taken";
        if (!why.empty()) {
            live_->cancel_ms = now;
            live_->dead_ms = now + int64_t(set_.rule.latency_s * 1000);
            live_->cancel_reason = why;
        }
    }
    if (!blocked.empty()) return;
    if (any_in_range(s, set_.rule, taken)) ++summary_.ticks_in_range;
    const auto c = choose(s, delay, set_.rule, taken);
    if (!c) return;
    ++summary_.ticks_candidate;
    if (live_) return;  // one order at a time, and none until a cancel has landed (it might have filled)

    const StrikeValue& v = s.strikes[c->strike];
    ShadowOrder o;
    o.id = next_id_++;
    o.ticker = v.market->ticker;
    o.strike = v.market->strike;
    o.side = c->side;
    o.price_e4 = c->yes_e4;
    o.ahead_e2 = c->size_e2;
    o.decided_ms = now;
    o.live_ms = now + int64_t(set_.rule.latency_s * 1000);
    o.p1 = c->p1;
    o.margin = c->margin;
    o.delay_s = delay;
    o.mean = s.dist->mean;
    o.width = s.dist->width;
    o.center = *s.center;
    o.tau_s = s.dist->tau_s;
    live_ = std::move(o);
    last_ = mark(s, live_->ticker);
    ++summary_.quotes;
}

void ShadowQuoter::finish(const std::map<std::string, bool>& results) {
    if (live_) {
        orders_.push_back(std::move(*live_));
        live_.reset();
    }
    for (ShadowOrder& o : orders_) {
        auto it = results.find(o.ticker);
        if (it != results.end()) o.result = it->second ? 1 : 0;
    }
}

const char* const kOrdersHeader =
    "model,event,settles,order,ticker,strike,decided,live,price,ahead,p1,margin,delta,dollar_vol,delay,mean,width,"
    "center,tau,cancel,cancel_reason,dead,trades_at,volume_at,trades_through,fill,bid_before,ask_before,bid_after,"
    "ask_after,p1_fill,center_fill,p1_10,center_10,p1_60,center_60,p1_300,center_300,result\n";
const char* const kOrdersHeaderMore =
    "model,event,settles,order,ticker,strike,decided,live,price,ahead,p1,margin,delta,dollar_vol,delay,mean,width,"
    "center,tau,cancel,cancel_reason,dead,trades_at,volume_at,trades_through,fill,bid_before,ask_before,bid_after,"
    "ask_after,p1_fill,center_fill,p1_10,center_10,p1_60,center_60,p1_300,center_300,result,side\n";
const char* const kEventsHeaderMore =
    "model,event,settles,seconds_window,seconds_open,seconds_candidate,quotes,fill,blocked,seconds_in_range\n";
const char* orders_header(const ShadowSettings& s) { return s.more_columns ? kOrdersHeaderMore : kOrdersHeader; }
const char* events_header(const ShadowSettings& s) { return s.more_columns ? kEventsHeaderMore : kEventsHeader; }
const char* const kTradesHeader = "model,event,order,ts,price,count,through,volume_at,ahead,filled\n";
const char* const kEventsHeader =
    "model,event,settles,seconds_window,seconds_open,seconds_candidate,quotes,fill,blocked\n";

std::string order_rows(const ShadowQuoter& q) {
    std::string out;
    const EventSummary& e = q.summary();
    for (const ShadowOrder& o : q.orders()) {
        std::string r = std::string(model_name(q.model())) + "," + e.event + "," + ms(e.settles_ms) + "," +
                        std::to_string(o.id) + "," + o.ticker + "," + num(o.strike, "%.2f") + "," + ms(o.decided_ms) +
                        "," + ms(o.live_ms) + "," + cents(o.price_e4) + "," + contracts(o.ahead_e2) + "," + num(o.p1) +
                        "," + num(o.margin.m) + "," + num(o.margin.delta) + "," + num(o.margin.dollar_vol) + "," +
                        num(o.delay_s, "%.3f") + "," + num(o.mean, "%.2f") + "," + num(o.width, "%.2f") + "," +
                        num(o.center, "%.2f") + "," + num(o.tau_s, "%.1f") + "," + ms(o.cancel_ms) + "," +
                        o.cancel_reason + "," + ms(o.cancel_ms < 0 ? -1 : o.dead_ms) + "," +
                        std::to_string(o.trades_at) + "," + contracts(o.volume_at_e2) + "," +
                        std::to_string(o.trades_through) + "," + ms(o.fill_ms);
        const bool f = o.fill_ms >= 0;
        auto m = [&](const Mark& k) { return f && k.set ? num(k.p1) + "," + num(k.center, "%.2f") : std::string("NA,NA"); };
        r += "," + (f && o.before_fill.set ? cents(o.before_fill.bid_e4) + "," + cents(o.before_fill.ask_e4) : "NA,NA");
        r += "," + (f && o.after_fill.set ? cents(o.after_fill.bid_e4) + "," + cents(o.after_fill.ask_e4) : "NA,NA");
        r += "," + m(o.before_fill) + "," + m(o.after[0]) + "," + m(o.after[1]) + "," + m(o.after[2]);
        r += "," + (o.result < 0 ? std::string("NA") : std::to_string(o.result));
        if (q.settings().more_columns) r += o.side == Buy::Yes ? ",yes" : ",no";
        r += "\n";
        out += r;
    }
    return out;
}

std::string trade_rows(const ShadowQuoter& q) {
    std::string out;
    for (const TradeSeen& t : q.trades()) {
        const auto o = std::find_if(q.orders().begin(), q.orders().end(), [&](const ShadowOrder& x) { return x.id == t.order; });
        out += std::string(model_name(q.model())) + "," + q.summary().event + "," + std::to_string(t.order) + "," +
               ms(t.trade.ts_ms) + "," + cents(t.trade.yes_e4) + "," + contracts(t.trade.count_e2) + "," +
               (t.through ? "1" : "0") + "," + contracts(t.volume_at_e2) + "," +
               (o == q.orders().end() ? std::string("NA") : contracts(o->ahead_e2)) + "," + (t.filled ? "1" : "0") + "\n";
    }
    return out;
}

std::string event_row(const ShadowQuoter& q) {
    const EventSummary& e = q.summary();
    const double tick = q.settings().tick_s;
    std::vector<std::pair<int, std::string>> why;
    for (const auto& [reason, n] : e.blocked) why.emplace_back(-n, reason);
    std::sort(why.begin(), why.end());
    std::string blocked;
    for (const auto& [n, reason] : why) blocked += (blocked.empty() ? "" : "; ") + reason + ": " + num(-n * tick, "%.0f") + " s";
    return std::string(model_name(q.model())) + "," + e.event + "," + ms(e.settles_ms) + "," +
           num(e.ticks_window * tick, "%.0f") + "," + num(e.ticks_open * tick, "%.0f") + "," +
           num(e.ticks_candidate * tick, "%.0f") + "," + std::to_string(e.quotes) + "," + ms(e.fill_ms) + ",\"" +
           blocked + "\"" + (q.settings().more_columns ? "," + num(e.ticks_in_range * tick, "%.0f") : std::string()) + "\n";
}
