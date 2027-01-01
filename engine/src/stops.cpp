#include "stops.hpp"
#include "money.hpp"
#include "schedule.hpp"
#include <chrono>
#include <cstdio>

namespace ch = std::chrono;

std::set<std::string> filled_tickers(const Orders& orders, const std::string& event) {
    std::set<std::string> out;
    for (const auto& [cid, o] : orders.all())
        if (o.intent.event == event && o.filled_e2 > 0) out.insert(o.intent.ticker);
    return out;
}

std::set<std::string> filled_strategies(const Orders& orders, const std::string& event) {
    std::set<std::string> out;
    for (const auto& [cid, o] : orders.all())
        if (o.intent.event == event && o.filled_e2 > 0) out.insert(strategy_of(cid));
    return out;
}

bool has_result(const Results& results, const std::string& event, const std::string& strategy) {
    const auto it = results.find(event);
    return it != results.end() && it->second.count(strategy);
}

std::map<std::string, int64_t> unresolved(const Orders& orders, const Results& results, int64_t now_s, const std::string& strategy) {
    std::map<std::string, int64_t> out;
    for (const auto& [cid, o] : orders.all()) {
        const std::string st = strategy_of(cid);
        if (o.filled_e2 <= 0 || (!strategy.empty() && st != strategy) || has_result(results, o.intent.event, st)) continue;
        const int64_t close = event_close_s(o.intent.event);
        if (close && close <= now_s) out[o.intent.event] = close;
    }
    return out;
}

std::vector<std::string> forgettable(const Orders& orders, const Results& results, bool keep_until_result, int64_t now_s) {
    std::map<std::string, bool> done;
    for (const auto& [cid, o] : orders.all()) {
        const int64_t close = event_close_s(o.intent.event);
        const bool waits = keep_until_result && o.filled_e2 > 0 && !has_result(results, o.intent.event, strategy_of(cid));
        const bool ok = close && now_s > close + 600 && terminal(o.state) && !waits;
        auto it = done.find(o.intent.event);
        done[o.intent.event] = (it == done.end() ? true : it->second) && ok;
    }
    std::vector<std::string> out;
    for (const auto& [event, ok] : done)
        if (ok) out.push_back(event);
    return out;
}

std::optional<EventResult> event_result(const Orders& orders, const std::string& event, const std::map<std::string, bool>& yes_won,
                                        const std::string& strategy) {
    EventResult r;
    r.close_s = event_close_s(event);
    for (const auto& [cid, o] : orders.all()) {
        if (o.intent.event != event || o.filled_e2 <= 0 || (!strategy.empty() && strategy_of(cid) != strategy)) continue;
        const auto w = yes_won.find(o.intent.ticker);
        if (w == yes_won.end()) return std::nullopt;
        const bool won = (o.intent.side == Buy::Yes) == w->second;
        // dollars x 1e4 per contract times contracts x 1e2 gives dollars x 1e6
        const int64_t pnl = ((won ? 10000 : 0) - o.intent.price_e4) * o.filled_e2 - o.fees_e4 * 100;
        r.pnl_e6 += pnl;
        if (!r.detail.empty()) r.detail += "; ";
        r.detail += cid + " bought " + (o.intent.side == Buy::Yes ? "YES" : "NO") + " x" + money::count_str(o.filled_e2) + " at " +
                    money::price_str(o.intent.price_e4) + " on " + o.intent.ticker + ", " + (w->second ? "YES" : "NO") + " won: " +
                    signed_dollars(pnl);
    }
    if (r.detail.empty()) return std::nullopt;   // nothing filled
    return r;
}

int64_t ny_day(int64_t utc_s) {
    const NyTime t = ny_time(utc_s);
    return int64_t(t.year) * 10000 + t.month * 100 + t.day;
}

int64_t next_ny_midnight(int64_t utc_s) {
    const NyTime t = ny_time(utc_s);
    const ch::year_month_day next{ch::sys_days{ch::year{t.year} / ch::month{t.month} / ch::day{t.day}} + ch::days{1}};
    char date[16];
    std::snprintf(date, sizeof date, "%04d-%02u-%02u", int(next.year()), unsigned(next.month()), unsigned(next.day()));
    return ny_to_utc(date, "00:00");
}

std::string signed_dollars(int64_t e6) {
    const int64_t cents = (e6 >= 0 ? e6 + 5000 : e6 - 5000) / 10000;
    if (cents == 0) return "$0.00";
    return std::string(cents > 0 ? "+$" : "-$") + money::format(cents > 0 ? cents : -cents, 2);
}

StopState stop_state(const Results& results, const std::map<std::string, int64_t>& waiting, int64_t now_s, const StopSettings& s) {
    StopState st;
    const int64_t today = ny_day(now_s);
    for (const auto& [event, by] : results) {
        const auto it = by.find(s.strategy);
        if (it == by.end()) continue;
        const EventResult& r = it->second;
        st.total_e6 += r.pnl_e6;
        if (ny_day(r.close_s) == today) st.day_e6 += r.pnl_e6;
    }
    if (s.basis_e6 <= 0) {
        st.why = "the balance the loss stops are shares of is unknown";
        return st;
    }
    st.stopped = st.total_e6 <= -s.total_stop_e6();
    st.paused = !st.stopped && st.day_e6 <= -s.day_pause_e6();
    if (st.stopped) {
        st.why = "the total loss stop: " + signed_dollars(st.total_e6) + " realized in total (stop at " + signed_dollars(-s.total_stop_e6()) +
                 "); the strategy's live test has failed, and only the owner can restart it";
    } else if (st.paused) {
        st.pause_until_s = next_ny_midnight(now_s);
        st.why = "the daily loss pause: " + signed_dollars(st.day_e6) + " realized today (pause at " + signed_dollars(-s.day_pause_e6()) +
                 "); quoting resumes at midnight New York time";
    } else {
        for (const auto& [event, close] : waiting)
            if (now_s - close >= s.result_wait_s) {
                st.why = "the result of " + event + " is still unknown " + std::to_string((now_s - close) / 60) +
                         " minutes after its close, so the loss stops can't be checked";
                break;
            }
    }
    return st;
}
