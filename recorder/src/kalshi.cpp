#include "kalshi.hpp"
#include "util.hpp"
#include <algorithm>
#include <random>

using namespace std::chrono_literals;
namespace od = simdjson::ondemand;

static std::string json_list(const std::set<std::string>& v) {
    std::string s = "[";
    for (auto& t : v) s += (s.size() > 1 ? "," : "") + json_quote(t);
    return s + "]";
}

void KalshiFeed::subscribe(const std::string& channel, const std::string& extra) {
    send("{\"id\":" + std::to_string(next_id_++) + ",\"cmd\":\"subscribe\",\"params\":{\"channels\":[" +
         json_quote(channel) + "]" + (extra.empty() ? "" : "," + extra) + "}}");
}

void KalshiFeed::on_message(int64_t t, std::string&& msg) {
    std::string type, channel, gap_channel;
    try {
        auto doc = parser_.iterate(msg.data(), msg.size(), msg.capacity());
        type = std::string(std::string_view(doc["type"]));
        int64_t sid = -1, seq = -1;
        if (doc["sid"].get(sid)) sid = -1;
        if (doc["seq"].get(seq)) seq = -1;
        if (type == "subscribed") {
            channel = std::string(std::string_view(doc["msg"]["channel"]));
            sids_[channel] = int64_t(doc["msg"]["sid"]);
        } else if (type == "error") {
            log_line(cfg_.name + " ERROR from Kalshi: " + msg);
        }
        if (sid >= 0 && seq >= 0) {
            auto [it, fresh] = seq_.try_emplace(sid, seq);
            if (!fresh) {
                if (seq != it->second + 1) {
                    for (auto& [c, s] : sids_) if (s == sid) gap_channel = c;
                    if (gap_channel.empty()) gap_channel = "sid " + std::to_string(sid);
                    std::string d = "{\"channel\":" + json_quote(gap_channel) + ",\"expected\":" +
                                    std::to_string(it->second + 1) + ",\"got\":" + std::to_string(seq) + "}";
                    log_line(cfg_.name + " GAP " + d);
                    event("gap", d);
                }
                it->second = seq;
            }
        }
    } catch (const simdjson::simdjson_error& e) {
        log_line(cfg_.name + " unparseable message (" + e.what() + "): " + msg.substr(0, 200));
        event("bad_message", json_quote(msg.substr(0, 2000)));
        return;
    }
    if (type == "error" || type == "ok" || type == "subscribed") {
        // Acks can list hundreds of tickers, so keep only errors in full.
        event(type, type == "error" ? msg : json_quote(channel));
        if (type == "error") reconnect("subscription error");
        return;
    }
    record(t, type, std::move(msg));
    if (!gap_channel.empty()) on_gap(gap_channel);
}

// ---- Markets ----

void KalshiMarkets::on_connect() {
    KalshiFeed::on_connect();
    subscribed_.clear();
    sync();
}

void KalshiMarkets::set_wanted(std::set<std::string> t) {
    wanted_ = std::move(t);
    sync();
}

void KalshiMarkets::sync() {
    if (!connected()) return;
    std::set<std::string> add;
    std::set_difference(wanted_.begin(), wanted_.end(), subscribed_.begin(), subscribed_.end(), std::inserter(add, add.end()));
    if (add.empty()) return;
    static const char* channels[] = {"orderbook_delta", "trade", "ticker"};
    if (subscribed_.empty()) {
        for (auto* c : channels) subscribe(c, "\"market_tickers\":" + json_list(add));
    } else {
        if (sids_.size() < std::size(channels)) return;  // not acknowledged yet; retried on the next poll
        for (auto* c : channels)
            send("{\"id\":" + std::to_string(next_id_++) + ",\"cmd\":\"update_subscription\",\"params\":{\"sid\":" +
                 std::to_string(sids_[c]) + ",\"action\":\"add_markets\",\"market_tickers\":" + json_list(add) + "}}");
    }
    // Settled markets are never removed: Kalshi drops them itself, and emptying a
    // filtered ticker or trade subscription would switch it to every Kalshi market.
    subscribed_.insert(add.begin(), add.end());
    log_line("kalshi_markets: added " + std::to_string(add.size()) + " markets");
    event("add_markets", json_list(add));
}

void KalshiMarkets::snapshot_all(const std::string& why) {
    auto it = sids_.find("orderbook_delta");
    if (!connected() || it == sids_.end()) return;
    std::set<std::string> t;
    std::set_intersection(wanted_.begin(), wanted_.end(), subscribed_.begin(), subscribed_.end(), std::inserter(t, t.end()));
    if (t.empty()) return;
    send("{\"id\":" + std::to_string(next_id_++) + ",\"cmd\":\"update_subscription\",\"params\":{\"sid\":" +
         std::to_string(it->second) + ",\"action\":\"get_snapshot\",\"market_tickers\":" + json_list(t) + "}}");
    event("snapshot_request", json_quote(why));
}

void KalshiMarkets::on_gap(const std::string& channel) {
    if (channel != "orderbook_delta" || now_ns() - last_gap_snapshot_ns_ < 5'000'000'000) return;
    last_gap_snapshot_ns_ = now_ns();
    snapshot_all("gap");
}

void KalshiMarkets::record(int64_t t, std::string_view type, std::string&& msg) {
    const char* stream = type == "orderbook_delta" || type == "orderbook_snapshot" ? "kalshi_book"
                         : type == "trade" ? "kalshi_trade" : type == "ticker" ? "kalshi_ticker" : "kalshi_other";
    ctx_.writer.write(stream, t, conn(), std::move(msg));
}

// ---- Reference ----

void KalshiReference::on_connect() {
    KalshiFeed::on_connect();
    subscribe("cfbenchmarks_value", "\"index_ids\":[\"BRTI\"]");
    subscribe("cfbenchmarks_value_5hz", "\"index_ids\":[\"BRTI\"]");
    subscribe("market_lifecycle_v2", "");
}

void KalshiReference::record(int64_t t, std::string_view type, std::string&& msg) {
    if (type.starts_with("cfbenchmarks_value")) {
        ctx_.writer.write(type.ends_with("5hz") ? "kalshi_index_5hz" : "kalshi_index", t, conn(), std::move(msg));
        return;
    }
    if (msg.find("KXBTCD") == std::string::npos) return;  // lifecycle covers every Kalshi market
    bool opened = msg.find("\"activated\"") != std::string::npos || msg.find("\"created\"") != std::string::npos;
    ctx_.writer.write("kalshi_lifecycle", t, conn(), std::move(msg));
    if (opened) on_new_market_();
}

// ---- Discovery ----

void KalshiDiscovery::start() {
    asio::co_spawn(ctx_.io, poll_loop(), asio::detached);
    asio::co_spawn(ctx_.io, check_loop(), asio::detached);
    asio::co_spawn(ctx_.io, hourly_loop(), asio::detached);
}

void KalshiDiscovery::poll_soon() { wake_.cancel(); }

static int64_t parse_iso_seconds(std::string_view s) {
    tm t{};
    std::string z(s.substr(0, 19));
    return strptime(z.c_str(), "%Y-%m-%dT%H:%M:%S", &t) ? timegm(&t) : 0;
}

asio::awaitable<bool> KalshiDiscovery::fetch(std::string status, int64_t open_before, std::set<std::string>& out) {
    std::string cursor;
    od::parser parser;
    do {
        std::string target = "/trade-api/v2/markets?series_ticker=KXBTCD&limit=1000&status=" + status +
                             (cursor.empty() ? "" : "&cursor=" + cursor);
        HttpResult r = co_await http_get(ctx_, kKalshiRestHost, target);
        if (r.status != 200) {
            log_line("market list: HTTP " + std::to_string(r.status));
            ctx_.writer.event("rest_error", "kalshi_rest", 0, std::to_string(r.status));
            co_return false;
        }
        ctx_.writer.event("rest_rtt_ns", "kalshi_rest", 0, std::to_string(r.recv_ns - r.sent_ns));
        bool news = false;
        r.body.reserve(r.body.size() + simdjson::SIMDJSON_PADDING);
        auto doc = parser.iterate(r.body.data(), r.body.size(), r.body.capacity());
        for (auto m : doc["markets"]) {
            std::string ticker{std::string_view(m["ticker"])};
            std::string_view open_time;
            if (open_before && (m["open_time"].get(open_time) || parse_iso_seconds(open_time) > open_before)) continue;
            news |= known_.insert(ticker).second;
            out.insert(std::move(ticker));
        }
        std::string_view c;
        cursor = doc["cursor"].get(c) ? "" : std::string(c);
        // Keep strikes and rules: whenever markets appear, and at least every 10 minutes.
        if (news || now_ns() - last_full_save_ns_ > 600'000'000'000) {
            if (status == "open") last_full_save_ns_ = now_ns();
            ctx_.writer.write("kalshi_market_list", r.recv_ns, 0, std::move(r.body));
        }
    } while (!cursor.empty());
    co_return true;
}

asio::awaitable<void> KalshiDiscovery::poll_loop() {
    for (;;) {
        try {
            std::set<std::string> open, all;
            // Subscribe up to 10 minutes before a market opens, so its first quotes are caught.
            if (co_await fetch("open", 0, open)) {
                all = open;
                co_await fetch("unopened", now_ns() / 1'000'000'000 + 600, all);
                open_ = std::move(open);
                markets_.set_wanted(std::move(all));
            }
        } catch (const std::exception& e) {
            log_line(std::string("market list failed: ") + e.what());
            ctx_.writer.event("rest_error", "kalshi_rest", 0, json_quote(e.what()));
        }
        co_await sleep_for(2s);  // floor between polls when woken early
        wake_.expires_after(18s);
        boost::system::error_code ec;
        co_await wake_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    }
}

asio::awaitable<void> KalshiDiscovery::check_loop() {
    std::mt19937 rng{std::random_device{}()};
    for (;;) {
        co_await sleep_for(60s);
        std::vector<std::string> pick;
        std::sample(open_.begin(), open_.end(), std::back_inserter(pick), 5, rng);
        for (auto& t : pick) {
            try {
                HttpResult r = co_await http_get(ctx_, kKalshiRestHost, "/trade-api/v2/markets/" + t + "/orderbook?depth=0");
                if (r.status == 200)
                    ctx_.writer.write("kalshi_rest_book", r.recv_ns, 0,
                                      "{\"ticker\":" + json_quote(t) + ",\"sent_ns\":" + std::to_string(r.sent_ns) +
                                          ",\"book\":" + r.body + "}");
                else
                    ctx_.writer.event("rest_error", "kalshi_rest_book", 0, std::to_string(r.status));
            } catch (const std::exception& e) {
                ctx_.writer.event("rest_error", "kalshi_rest_book", 0, json_quote(e.what()));
            }
        }
    }
}

// Starts each hourly file with full books, so files can be read on their own.
asio::awaitable<void> KalshiDiscovery::hourly_loop() {
    for (;;) {
        int64_t s = now_ns() / 1'000'000'000;
        co_await sleep_for(std::chrono::seconds(3600 - s % 3600 + 5));
        markets_.snapshot_all("hourly");
    }
}
