#include "market.hpp"
#include "forecast.hpp"
#include <simdjson.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>

namespace oj = simdjson::ondemand;

namespace {
oj::parser& outer_parser() {
    static oj::parser p;
    return p;
}
oj::parser& inner_parser() {
    static oj::parser p;
    return p;
}

// A price sent as text ("49294.07") or as a number; nullopt if neither or not positive.
std::optional<double> price(oj::value v) {
    oj::json_type t;
    if (v.type().get(t)) return std::nullopt;
    double d = 0;
    if (t == oj::json_type::number) {
        if (v.get_double().get(d)) return std::nullopt;
    } else if (t == oj::json_type::string) {
        std::string_view s;
        if (v.get_string().get(s)) return std::nullopt;
        if (std::from_chars(s.data(), s.data() + s.size(), d).ec != std::errc()) return std::nullopt;
    } else {
        return std::nullopt;
    }
    if (!(d > 0) || !std::isfinite(d)) return std::nullopt;
    return d;
}

std::optional<double> mid(std::optional<double> bid, std::optional<double> ask) {
    if (!bid || !ask || *ask < *bid) return std::nullopt;
    return (*bid + *ask) / 2;
}

// The first price of an order book side: [["49306.87","1.10006828"], ...]
std::optional<double> best(oj::object& book, std::string_view side) {
    oj::array levels;
    if (book[side].get_array().get(levels)) return std::nullopt;
    for (auto level : levels) {
        oj::array pq;
        if (level.get_array().get(pq)) return std::nullopt;
        for (auto p : pq) {
            oj::value v;
            if (p.get(v)) return std::nullopt;
            return price(v);
        }
    }
    return std::nullopt;
}
}  // namespace

void Market::index5(int64_t recv_ns, std::string_view line) {
    simdjson::padded_string buf(line);
    oj::document doc;
    if (outer_parser().iterate(buf).get(doc)) return;
    oj::value v;
    if (doc["d"]["msg"]["value_usd"].get(v)) return;
    auto value = price(v);
    if (value && recv_ns >= center_ns_) {
        center_ = *value;
        center_ns_ = recv_ns;
    }
}

void Market::index1(int64_t, std::string_view line) {
    simdjson::padded_string buf(line);
    oj::document doc;
    if (outer_parser().iterate(buf).get(doc)) return;
    std::string_view data;
    if (doc["d"]["msg"]["data"].get_string().get(data)) return;  // the print itself, sent as a string of JSON
    simdjson::padded_string inner(data);
    oj::document d;
    if (inner_parser().iterate(inner).get(d)) return;
    int64_t t = 0;
    if (d["time"].get_int64().get(t)) return;
    oj::value v;
    if (d["value"].get(v)) return;
    auto value = price(v);
    if (!value) return;
    const int64_t sec = t - t % 1000;
    prints_[sec] = *value;
    prints_.erase(prints_.begin(), prints_.lower_bound(sec - 5 * 60'000));
    const int64_t step = sec - sec % kStepMs;
    steps_.try_emplace(step, *value);  // prints arrive in order, so the first one in a step is its value
    steps_.erase(steps_.begin(), steps_.lower_bound(sec - kKeepMs));
    if (sec >= last_print_ms_) {
        last_print_ms_ = sec;
        last_print_ = *value;
    }
}

void Market::quote(Venue venue, int64_t recv_ns, std::string_view line) {
    simdjson::padded_string buf(line);
    oj::document doc;
    if (outer_parser().iterate(buf).get(doc)) return;
    oj::object d;
    if (doc["d"].get_object().get(d)) return;
    std::optional<double> m;
    if (venue == Venue::Kraken) {  // {"channel":"ticker","type":"update","data":[{"bid":..,"ask":..}]}
        std::string_view channel;
        if (d["channel"].get_string().get(channel) || channel != "ticker") return;
        oj::array data;
        if (d["data"].get_array().get(data)) return;
        for (auto item : data) {
            oj::object o;
            if (item.get_object().get(o)) return;
            oj::value b, a;
            if (o["bid"].get(b)) return;
            auto bid = price(b);
            if (o["ask"].get(a)) return;
            m = mid(bid, price(a));
            break;
        }
    } else if (venue == Venue::Gemini) {  // {"s":"btcusd","b":"49298.08","a":"49307.86",...}
        oj::value b, a;
        if (d["b"].get(b)) return;
        auto bid = price(b);
        if (d["a"].get(a)) return;
        m = mid(bid, price(a));
    } else {  // {"data":{"bids":[["49306.87","1.1"],...],"asks":[...]},"event":"data"}
        oj::object book;
        if (d["data"].get_object().get(book)) return;
        auto bid = best(book, "bids");
        m = mid(bid, best(book, "asks"));
    }
    if (!m) return;
    auto& slot = mids_[size_t(venue)];
    if (recv_ns >= slot.second) slot = {*m, recv_ns};
}

std::optional<double> Market::center(int64_t now_ns, int64_t max_age_ns) const {
    if (center_ns_ == 0 || now_ns - center_ns_ > max_age_ns) return std::nullopt;
    return center_;
}

std::optional<double> Market::exchange_price(int64_t now_ns, int* venues) const {
    std::vector<double> fresh;
    for (auto& [value, at] : mids_)
        if (at > 0 && now_ns - at <= kQuoteFreshNs) fresh.push_back(value);
    if (venues) *venues = int(fresh.size());
    if (fresh.empty()) return std::nullopt;
    std::sort(fresh.begin(), fresh.end());
    const size_t n = fresh.size();
    return n % 2 ? fresh[n / 2] : (fresh[n / 2 - 1] + fresh[n / 2]) / 2;
}

std::pair<double, int> Market::prints(int64_t first_ms, int64_t last_ms) const {
    double sum = 0;
    int n = 0;
    for (auto it = prints_.lower_bound(first_ms); it != prints_.end() && it->first <= last_ms; ++it) {
        sum += it->second;
        ++n;
    }
    return {sum, n};
}

std::pair<double, int> Market::window_prints(int64_t now_ms) const {
    const int64_t settles = next_settlement(now_ms);
    if (now_ms < settles - 60'000) return {0.0, 0};
    return prints(settles - 60'000, std::min(now_ms, settles - 1000));
}

std::vector<std::pair<int64_t, double>> Market::history(int64_t now_ms) const {
    std::vector<std::pair<int64_t, double>> out;
    const int64_t last = now_ms - now_ms % kStepMs;
    for (auto it = steps_.lower_bound(last - 24 * 3'600'000); it != steps_.end() && it->first <= last; ++it) out.push_back(*it);
    return out;
}

std::optional<double> Market::change24h_pct(int64_t now_ms) const {
    const int64_t then = now_ms - now_ms % kStepMs - 24 * 3'600'000;
    auto it = steps_.find(then);
    if (it == steps_.end() || last_print_ms_ < now_ms - 60'000) return std::nullopt;
    return (last_print_ / it->second - 1) * 100;
}
