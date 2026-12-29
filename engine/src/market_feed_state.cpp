#include "market_feed_state.hpp"
#include <simdjson.h>
#include <algorithm>

namespace dom = simdjson::dom;

namespace {
dom::parser& parser() {
    static dom::parser p;
    return p;
}

// A message in the recorder's line format, which KalshiBooks and Market read.
std::string wrap(int64_t recv_ns, int conn, std::string_view msg) {
    std::string s = "{\"r\":" + std::to_string(recv_ns) + ",\"c\":" + std::to_string(conn) + ",\"d\":";
    s.append(msg);
    s += '}';
    return s;
}

// Tickers as a JSON list. Kalshi's tickers are letters, digits, '-' and '.', so they need no escaping.
std::string json_list(const std::set<std::string>& v) {
    std::string s = "[";
    for (auto& t : v) s += (s.size() > 1 ? ",\"" : "\"") + t + "\"";
    return s + "]";
}

bool is_book(std::string_view type) { return type == "orderbook_snapshot" || type == "orderbook_delta"; }
}  // namespace

std::string MarketFeedState::command(const std::string& cmd, const std::string& params) {
    return "{\"id\":" + std::to_string(next_id_++) + ",\"cmd\":\"" + cmd + "\",\"params\":{" + params + "}}";
}

std::optional<int64_t> MarketFeedState::book_sid() const {
    auto it = sids_.find("orderbook_delta");
    if (it == sids_.end()) return std::nullopt;
    return it->second;
}

bool MarketFeedState::subscribed() const { return book_sid().has_value(); }

std::set<std::string> MarketFeedState::live_subscribed(int64_t now_ns) const {
    std::set<std::string> t;
    for (auto& m : wanted_) {
        const MarketInfo* info = books_.market(m);
        if (subscribed_.count(m) && !(info && info->close_ms * 1'000'000 <= now_ns)) t.insert(m);
    }
    return t;
}

size_t MarketFeedState::trusted() const {
    return std::count_if(wanted_.begin(), wanted_.end(), [&](const std::string& t) { return books_.quote(t).has_value(); });
}

std::vector<std::string> MarketFeedState::take_notes() { return std::exchange(notes_, {}); }

std::vector<std::string> MarketFeedState::on_connected(int conn, int64_t now_ns) {
    conn_ = conn;
    sids_.clear();
    seq_.clear();
    subscribed_.clear();
    asked_ns_.clear();
    book_sent_ = pending_snapshot_ = false;
    books_.lost();   // nothing from the old connection holds until its snapshot comes again
    std::vector<std::string> out{command("subscribe", "\"channels\":[\"cfbenchmarks_value\"],\"index_ids\":[\"BRTI\"]"),
                                 command("subscribe", "\"channels\":[\"cfbenchmarks_value_5hz\"],\"index_ids\":[\"BRTI\"]")};
    for (auto& c : sync(now_ns)) out.push_back(std::move(c));
    return out;
}

void MarketFeedState::on_disconnected() {
    sids_.clear();
    book_sent_ = pending_snapshot_ = false;
    books_.lost();
}

std::vector<std::string> MarketFeedState::set_markets(std::string_view rest_body, int64_t now_ns,
                                                      const std::function<bool(const MarketInfo&)>& want) {
    std::vector<std::string> tickers;
    {
        dom::element doc;
        dom::array list;
        if (parser().parse(rest_body.data(), rest_body.size()).get(doc) || doc["markets"].get_array().get(list)) {
            notes_.push_back("market list unreadable; the wanted markets are unchanged");
            return {};
        }
        for (dom::element m : list) {
            std::string_view t;
            if (!m["ticker"].get_string().get(t)) tickers.emplace_back(t);
        }
    }
    books_.market_list(wrap(now_ns, conn_, rest_body));
    std::set<std::string> next;
    for (auto& t : tickers) {
        const MarketInfo* m = books_.market(t);
        if (m && m->close_ms * 1'000'000 > now_ns && (!want || want(*m))) next.insert(t);
    }
    if (next != wanted_) {
        size_t added = 0;
        for (auto& t : next) added += !wanted_.count(t);
        notes_.push_back("wanted markets: " + std::to_string(next.size()) + " (" + std::to_string(added) + " new, " +
                         std::to_string(wanted_.size() + added - next.size()) + " dropped)");
    }
    wanted_ = std::move(next);
    // Markets closed over an hour ago: nothing more will come for them.
    const int64_t cutoff_ms = now_ns / 1'000'000 - 3'600'000;
    for (auto it = subscribed_.begin(); it != subscribed_.end();) {
        const MarketInfo* m = books_.market(*it);
        if (!wanted_.count(*it) && m && m->close_ms < cutoff_ms) {
            asked_ns_.erase(*it);
            it = subscribed_.erase(it);
        } else {
            ++it;
        }
    }
    books_.forget(cutoff_ms);
    return sync(now_ns);
}

std::vector<std::string> MarketFeedState::sync(int64_t now_ns) {
    std::set<std::string> add;
    std::set_difference(wanted_.begin(), wanted_.end(), subscribed_.begin(), subscribed_.end(), std::inserter(add, add.end()));
    if (add.empty() || conn_ == 0) return {};
    std::string cmd;
    if (!book_sent_) {
        cmd = command("subscribe", "\"channels\":[\"orderbook_delta\"],\"market_tickers\":" + json_list(add));
        book_sent_ = true;
    } else if (auto sid = book_sid()) {
        cmd = command("update_subscription", "\"sid\":" + std::to_string(*sid) + ",\"action\":\"add_markets\",\"market_tickers\":" +
                                                 json_list(add));
    } else {
        return {};   // waiting for Kalshi to acknowledge the subscription; sent with its acknowledgment
    }
    // Settled markets are never removed: Kalshi drops them itself.
    for (auto& t : add) {
        subscribed_.insert(t);
        asked_ns_[t] = now_ns;
    }
    notes_.push_back("order books: subscribing to " + std::to_string(add.size()) + " markets");
    return {cmd};
}

std::string MarketFeedState::snapshot_request(int64_t now_ns, const std::set<std::string>& tickers, const std::string& why) {
    last_request_ns_ = now_ns;
    pending_snapshot_ = false;
    ++requests_;
    for (auto& t : tickers) asked_ns_[t] = now_ns;
    notes_.push_back("order books: snapshots asked for " + std::to_string(tickers.size()) + " markets (" + why + ")");
    return command("update_subscription", "\"sid\":" + std::to_string(*book_sid()) + ",\"action\":\"get_snapshot\",\"market_tickers\":" +
                                              json_list(tickers));
}

std::vector<std::string> MarketFeedState::on_message(int64_t recv_ns, std::string_view msg) {
    std::string type, channel;
    int64_t sid = -1, seq = -1, ack_sid = -1;
    {
        dom::element doc;
        std::string_view s;
        if (parser().parse(msg.data(), msg.size()).get(doc) || doc["type"].get_string().get(s)) {
            notes_.push_back("unreadable message: " + std::string(msg.substr(0, 200)));
            return {};
        }
        type = s;
        if (doc["sid"].get_int64().get(sid)) sid = -1;
        if (doc["seq"].get_int64().get(seq)) seq = -1;
        if (type == "subscribed" && !doc["msg"]["channel"].get_string().get(s) && !doc["msg"]["sid"].get_int64().get(ack_sid))
            channel = s;
    }
    if (lose_next_ && is_book(type)) {
        lose_next_ = false;
        notes_.push_back("order books: a " + type + " message dropped on purpose (test)");
        return {};
    }
    ++messages_;
    std::vector<std::string> out;

    bool book_gap = false;
    if (sid >= 0 && seq >= 0) {
        auto [it, fresh] = seq_.try_emplace(sid, seq);
        if (!fresh) {
            if (seq != it->second + 1) {
                const std::string jump = "expected " + std::to_string(it->second + 1) + ", got " + std::to_string(seq);
                if (book_sid() == sid) {
                    ++gaps_;
                    book_gap = true;
                    notes_.push_back("order books: messages lost (" + jump + "); every book untrusted until its snapshot");
                } else {
                    ++index_gaps_;
                    notes_.push_back("index: messages lost on subscription " + std::to_string(sid) + " (" + jump + ")");
                }
            }
            it->second = seq;
        }
    }
    if (book_gap) {
        books_.lost();   // before this message, which may itself be a fresh snapshot
        pending_snapshot_ = true;
        if (recv_ns - last_request_ns_ >= kSnapshotEveryNs) {
            const auto t = live_subscribed(recv_ns);
            if (!t.empty()) out.push_back(snapshot_request(recv_ns, t, "lost messages"));
        }
    }

    if (type == "subscribed") {
        if (!channel.empty()) {
            sids_[channel] = ack_sid;
            notes_.push_back("subscribed to " + channel);
            if (channel == "orderbook_delta")
                for (auto& c : sync(recv_ns)) out.push_back(std::move(c));
        }
    } else if (type == "error") {
        ++errors_;
        error_ = std::string(msg.substr(0, 300));
        notes_.push_back("error from Kalshi: " + error_);
    } else if (is_book(type)) {
        books_.book(wrap(recv_ns, conn_, msg));
    } else if (type == "cfbenchmarks_value_5hz") {
        market_.index5(recv_ns, wrap(recv_ns, conn_, msg));
        last_index_ns_ = recv_ns;
    } else if (type == "cfbenchmarks_value") {
        market_.index1(recv_ns, wrap(recv_ns, conn_, msg));
        last_index_ns_ = recv_ns;
    }
    return out;
}

std::vector<std::string> MarketFeedState::tick(int64_t now_ns) {
    if (!subscribed() || now_ns - last_request_ns_ < kSnapshotEveryNs) return {};
    // After lost messages, every subscribed market; otherwise those still untrusted 5 seconds after they were asked
    // for. Markets past their close are left out: Kalshi has nothing more to send for them.
    std::set<std::string> t;
    for (auto& m : live_subscribed(now_ns)) {
        if (books_.quote(m)) continue;
        auto asked = asked_ns_.find(m);
        if (pending_snapshot_ || asked == asked_ns_.end() || now_ns - asked->second >= kSnapshotEveryNs) t.insert(m);
    }
    if (t.empty()) {
        pending_snapshot_ = false;
        return {};
    }
    return {snapshot_request(now_ns, t, pending_snapshot_ ? "lost messages" : "books still untrusted")};
}
