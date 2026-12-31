#include "quoter.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace {
constexpr int64_t kMarkS[3] = {10, 60, 300};
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

const StrikeValue* strike_of(const Snapshot& s, const std::string& ticker) {
    for (const StrikeValue& v : s.strikes)
        if (v.market && v.market->ticker == ticker) return &v;
    return nullptr;
}

std::string num(double v, const char* fmt = "%.6g") {
    if (!std::isfinite(v)) return "NA";
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}
std::string cents(int64_t e4) { return e4 < 0 ? "NA" : num(double(e4) / 100, "%.2f"); }
std::string quoted(const std::string& t) {
    std::string o = "\"";
    for (char c : t) o += c == '"' ? std::string("\"\"") : std::string(1, c);
    return o + "\"";
}
}  // namespace

const char* action_name(QuoteAction::Kind k) {
    switch (k) {
        case QuoteAction::Place: return "place";
        case QuoteAction::Cancel: return "cancel";
        case QuoteAction::Renew: return "renew";
        default: return "none";
    }
}

int64_t Quoter::expiry(const Order& o) const {
    auto it = expiry_.find(o.intent.client_id);
    return it == expiry_.end() ? o.intent.expire_s : it->second;
}

bool Quoter::in_daily_pause(int64_t now_s) const {
    if (!set_.daily_pause) return false;
    for (int64_t t : {now_s - set_.pause_margin_s, now_s, now_s + set_.pause_margin_s}) {
        const NyTime n = ny_time(t);
        if (n.seconds >= set_.daily_pause->first && n.seconds < set_.daily_pause->second) return true;
    }
    return false;
}

// Why no order may rest now, in the order checked; "" when nothing stops one.
std::string Quoter::blocked(const Snapshot& s, const QuoteGate& g, int64_t now_ms) const {
    if (!g.stop.empty()) return g.stop;   // first: the total stop also halts the account
    if (!g.account_ready) return "account not ready";
    if (!g.feed_connected) return "market feed disconnected";
    if (s.book_age_ms < 0 || s.book_age_ms > set_.max_book_age_ms) return "no book messages for over " + std::to_string(set_.max_book_age_ms / 1000) + " s";
    if (!g.trading_active) return "exchange not trading";
    const int64_t now_s = now_ms / 1000;
    if (in_daily_pause(now_s)) return "the exchange's daily pause";
    if (std::string q = quote_blocked(s, set_.rule); !q.empty()) return q;
    const int64_t open_s = s.strikes.empty() || !s.strikes.front().market ? 0 : s.strikes.front().market->open_ms / 1000;
    const Window w = sched_.at(now_s, open_s, s.settles_ms / 1000);
    if (!w.open_orders) return w.why;
    return "";
}

QuoteAction Quoter::decide(const Snapshot& s, const Orders& orders, const QuoteGate& g, int64_t now_ms) {
    QuoteAction a;
    const int64_t now_s = now_ms / 1000;
    const int64_t latest_expiry = s.settles_ms / 1000 - set_.rule.cutoff_ms / 1000;   // never rest past the cutoff
    a.delay_s = data_delay_s(s, set_.tick_s);

    // An order of ours still live, on any event: wait on it, cancel it or renew it.
    for (const auto& [cid, o] : orders.all()) {
        if (!ours(o) || terminal(o.state)) continue;
        a.cid = cid;
        a.ticker = o.intent.ticker;
        a.price_e4 = yes_price_e4(o.intent);
        if (o.state == State::Intent || o.state == State::Sent || o.state == State::Unknown) {
            a.why = "waiting for Kalshi's answer on " + cid;
            return a;
        }
        if (o.state == State::CancelPending) {
            // Kalshi usually confirms within a second; past `recancel_ms` the cancel is sent again.
            if (now_ms - o.updated_ns / 1'000'000 >= set_.recancel_ms) {
                a.kind = QuoteAction::Cancel;
                a.why = "cancel not confirmed";
            } else {
                a.why = "waiting for the cancel of " + cid + " to land";
            }
            return a;
        }
        std::string why;
        if (o.filled_e2 > 0) why = "filled";   // what is left of a partly filled order: one contract per event
        else if (o.intent.event != s.event) why = "event over";
        else why = blocked(s, g, now_ms);
        if (why.empty()) why = cancel_reason(s, o.intent.ticker, a.price_e4, a.delay_s, set_.rule);
        if (!why.empty()) {
            a.kind = QuoteAction::Cancel;
            a.why = why;
            return a;
        }
        const int64_t exp = expiry(o), next = std::min(now_s + set_.expiry_s, latest_expiry);
        auto wait = renew_wait_.find(cid);
        if (exp - now_s <= set_.renew_s && next > exp && (wait == renew_wait_.end() || now_ms >= wait->second)) {
            a.kind = QuoteAction::Renew;
            a.expire_s = next;
        }
        return a;
    }
    a.cid.clear();

    // Nothing live: may a new order go up in this event?
    if (!g.stop.empty()) {
        a.why = g.stop;
        return a;
    }
    if (s.event.empty()) {
        a.why = "no markets for this hour";
        return a;
    }
    int count = 0;
    int64_t last_ms = 0;
    for (const auto& [cid, o] : orders.all()) {
        if (!ours(o) || o.intent.event != s.event) continue;
        if (o.filled_e2 > 0) {
            a.why = "filled in this event";
            return a;
        }
        ++count;
        last_ms = std::max(last_ms, o.updated_ns / 1'000'000);
    }
    if (count >= set_.max_orders) {
        a.why = "this event's limit of " + std::to_string(set_.max_orders) + " orders reached";
        return a;
    }
    if (last_ms && now_ms < last_ms + set_.retry_ms) {
        a.why = "waiting after the last order";
        return a;
    }
    if (auto h = hold_.find(s.event); h != hold_.end() && now_ms < h->second.first) {
        a.why = h->second.second;
        return a;
    }
    if (a.why = blocked(s, g, now_ms); !a.why.empty()) return a;
    const auto c = choose(s, a.delay_s, set_.rule);
    if (!c) {
        a.why = "no strike qualifies";
        return a;
    }
    const int64_t expire = std::min(now_s + set_.expiry_s, latest_expiry);
    if (expire < now_s + 5) {
        a.why = "cutoff";
        return a;
    }
    const StrikeValue& v = s.strikes[c->strike];
    Intent& i = a.intent;
    i.client_id = set_.prefix + "-" + std::to_string(now_ms) + "-" + std::to_string(++seq_);
    i.ticker = v.market->ticker;
    i.event = s.event;
    i.side = Buy::No;   // a resting YES ask is a NO bid at 100 minus the ask
    i.price_e4 = 10000 - c->ask_e4;
    i.count_e2 = 100;
    i.rest = true;
    i.expire_s = expire;
    char why[160];
    std::snprintf(why, sizeof why, "E9-M: YES ask %lld c, p1 %.2f c, margin %.2f c", (long long)(c->ask_e4 / 100), c->p1 * 100,
                  c->margin.m * 100);
    i.reason = why;
    a.kind = QuoteAction::Place;
    a.candidate = c;
    a.cid = i.client_id;
    a.ticker = i.ticker;
    a.price_e4 = c->ask_e4;
    return a;
}

std::vector<QuoteNote> Quoter::notes(const Snapshot& s, const Orders& orders, int64_t now_ms) {
    std::vector<QuoteNote> out;
    auto note = [&](const std::string& event, const std::string& cid, const std::string& ticker, int64_t price_e4,
                    const std::string& what, const std::string& detail) {
        QuoteNote n{now_ms, event, cid, ticker, what, price_e4, kNaN, kNaN, -1, -1, detail};
        if (const StrikeValue* v = strike_of(s, ticker)) {
            n.p1 = v->p1;
            if (v->quote) n.bid_e4 = v->quote->bid_e4, n.ask_e4 = v->quote->ask_e4;
        }
        if (s.center) n.center = *s.center;
        out.push_back(n);
    };
    const bool first = !primed_;
    primed_ = true;
    for (auto it = seen_.begin(); it != seen_.end();)
        it = orders.find(it->first) ? std::next(it) : seen_.erase(it);
    for (auto it = filled_.begin(); it != filled_.end();)
        it = orders.find(*it) ? std::next(it) : filled_.erase(it);
    for (const auto& [cid, o] : orders.all()) {
        if (!ours(o)) continue;
        const int64_t price = yes_price_e4(o.intent);
        if (o.filled_e2 > 0 && !fills_.count(cid) && !filled_.count(cid)) {
            filled_.insert(cid);
            const int64_t at = o.updated_ns > 0 ? std::min(now_ms, o.updated_ns / 1'000'000) : now_ms;
            if (!first) {
                fills_[cid] = Fill{o.intent.event, o.intent.ticker, price, at, 0};
                note(o.intent.event, cid, o.intent.ticker, price, "filled", "fees " + num(double(o.fees_e4) / 100, "%.2f") + " c");
            }
        }
        const char* what = o.state == State::Resting ? "resting" : o.state == State::Canceled ? "canceled"
                         : o.state == State::Rejected ? "rejected" : nullptr;
        std::string& last = seen_[cid];
        if (!what || last == what) continue;
        last = what;
        if (!first) note(o.intent.event, cid, o.intent.ticker, price, what, o.note);
    }
    for (auto it = fills_.begin(); it != fills_.end();) {
        Fill& f = it->second;
        while (f.marks < 3 && now_ms >= f.ms + kMarkS[f.marks] * 1000) {
            note(f.event, it->first, f.ticker, f.price_e4, "mark" + std::to_string(kMarkS[f.marks]),
                 std::to_string((now_ms - f.ms) / 1000) + " s after the fill");
            ++f.marks;
        }
        it = f.marks >= 3 ? fills_.erase(it) : std::next(it);
    }
    return out;
}

const char* const kQuoteLogHeader =
    "ms,event,cid,what,ticker,strike,price,p1,margin,delta,dollar_vol,delay,bid,ask,ask_size,center,mean,width,tau,detail\n";

std::string quote_log_head(int64_t ms, const Snapshot& s, const QuoteAction& a) {
    const StrikeValue* v = strike_of(s, a.ticker);
    const double p1 = a.candidate ? a.candidate->p1 : v ? v->p1 : kNaN;
    std::string r = std::to_string(ms) + "," + s.event + "," + a.cid + "," + action_name(a.kind) + "," + a.ticker + "," +
                    (v ? num(v->market->strike, "%.2f") : "NA") + "," + cents(a.price_e4) + "," + num(p1) + ",";
    r += a.candidate ? num(a.candidate->margin.m) + "," + num(a.candidate->margin.delta) + "," + num(a.candidate->margin.dollar_vol)
                     : std::string("NA,NA,NA");
    r += "," + num(a.delay_s, "%.3f") + ",";
    r += v && v->quote ? cents(v->quote->bid_e4) + "," + cents(v->quote->ask_e4) + "," + num(double(v->quote->ask_size_e2) / 100, "%.2f")
                       : std::string("NA,NA,NA");
    r += "," + (s.center ? num(*s.center, "%.2f") : std::string("NA")) + ",";
    r += s.dist ? num(s.dist->mean, "%.2f") + "," + num(s.dist->width, "%.2f") + "," + num(s.dist->tau_s, "%.1f") : std::string("NA,NA,NA");
    return r;
}

std::string quote_log_tail(const QuoteAction& a, const std::string& outcome) {
    std::string detail = a.kind == QuoteAction::Renew ? "expiry " + std::to_string(a.expire_s) : a.why;
    if (!outcome.empty()) detail += (detail.empty() ? "" : "; ") + outcome;
    return "," + quoted(detail) + "\n";
}

std::string quote_log_line(const QuoteNote& n) {
    return std::to_string(n.ms) + "," + n.event + "," + n.cid + "," + n.what + "," + n.ticker + ",NA," + cents(n.price_e4) + "," +
           num(n.p1) + ",NA,NA,NA,NA," + cents(n.bid_e4) + "," + cents(n.ask_e4) + ",NA," + num(n.center, "%.2f") + ",NA,NA,NA," +
           quoted(n.detail) + "\n";
}
