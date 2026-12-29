#include "account_state.hpp"
#include "money.hpp"
#include "schedule.hpp"
#include <simdjson.h>
#include <iterator>
#include <set>

namespace dom = simdjson::dom;

namespace {
dom::parser& parser() {
    static dom::parser p;
    return p;
}
const char* const kChannelNames[] = {"fill", "user_orders", "market_positions", "order_group_updates"};
static_assert(std::size(kChannelNames) == AccountState::kChannels);

std::string cents(int64_t e4) { return money::format(e4, 2) + "c"; }  // 500 (dollars x 10,000) is "5.00c"
}  // namespace

std::vector<std::string> AccountState::subscribe_commands() {
    std::vector<std::string> out;
    int id = 1;
    for (const char* c : kChannelNames)
        out.push_back("{\"id\":" + std::to_string(id++) + ",\"cmd\":\"subscribe\",\"params\":{\"channels\":[\"" + c + "\"]}}");
    return out;
}

void AccountState::on_disconnect() {
    sids_.clear();
    last_seq_.clear();
}

std::string AccountState::on_message(const std::string& msg, int64_t ns) {
    dom::element doc;
    std::string_view type;
    if (parser().parse(msg).get(doc) || doc["type"].get_string().get(type)) return "unreadable message: " + msg.substr(0, 200);

    if (type == "subscribed") {
        std::string_view channel;
        int64_t sid = 0;
        if (doc["msg"]["channel"].get_string().get(channel) || doc["msg"]["sid"].get_int64().get(sid)) return "";
        sids_[std::string(channel)] = sid;
        return "subscribed to " + std::string(channel);
    }
    if (type == "error") {
        int64_t code = 0;
        std::string_view text;
        if (doc["msg"]["code"].get_int64().get(code)) code = -1;
        if (doc["msg"]["msg"].get_string().get(text)) text = "";
        last_error_ = "Kalshi error " + std::to_string(code) + (text.empty() ? "" : ": " + std::string(text));
        return last_error_;
    }
    if (type == "user_order") {
        auto u = parse_user_order(msg);
        if (!u) return "unreadable order update";
        ++orders_seen_;
        const Order* o = ledger_.orders().by_order_id(u->order_id);
        if (!o && !u->client_order_id.empty()) o = ledger_.orders().find(u->client_order_id);
        if (!o) {
            foreign_.push_back("order " + u->order_id + " on " + u->ticker + " (" + u->status + ") is not in the journal");
            return "order not ours: " + u->order_id + " on " + u->ticker + ", " + u->status;
        }
        const std::string cid = o->intent.client_id;
        const bool fits = ledger_.status(u->order_id, cid, u->status, u->fill_e2, u->remaining_e2, u->kalshi_ms, ns);
        return "order " + cid + " " + u->status + ", filled " + money::count_str(u->fill_e2) + ", remaining " +
               money::count_str(u->remaining_e2) + (fits ? "" : " (did not fit our record; Kalshi's kept)");
    }
    if (type == "fill") {
        auto f = parse_fill(msg);
        if (!f) return "unreadable fill";
        ++fills_seen_;
        const Order* o = ledger_.orders().by_order_id(f->order_id);
        if (!o && !f->client_order_id.empty()) o = ledger_.orders().find(f->client_order_id);
        const std::string what = money::count_str(f->count_e2) + " on " + f->ticker + " at YES " + cents(f->yes_price_e4) +
                                 ", fee $" + money::format(f->fee_e4, 4);
        if (!o) {
            foreign_.push_back("fill " + f->trade_id + " (" + what + ") is not on an order in the journal");
            return "fill not ours: " + what;
        }
        const std::string cid = o->intent.client_id;
        if (o->trade_ids.count(f->trade_id)) return "fill " + cid + " " + what + " (seen already)";
        const bool fits = ledger_.fill(f->trade_id, f->order_id, cid, f->count_e2, f->fee_e4, ns);
        return "fill " + cid + " " + what + (fits ? "" : " (did not fit our record)");
    }
    if (type == "market_position") {
        auto p = parse_market_position(msg);
        if (!p) return "unreadable position";
        ++positions_seen_;
        positions_[p->ticker] = *p;
        return "position " + p->ticker + " " + money::count_str(p->position_e2);
    }
    if (type == "order_group_updates") {
        auto u = parse_group_update(msg);
        if (!u) return "unreadable order group update";
        ++group_updates_seen_;
        std::string gap;
        auto last = last_seq_.find(u->sid);
        if (last != last_seq_.end() && u->seq != last->second + 1) {
            group_gap_ = true;
            gap = " (order group updates " + std::to_string(last->second + 1) + " to " + std::to_string(u->seq - 1) + " missed)";
        }
        last_seq_[u->sid] = u->seq;
        GroupInfo* g = find_group(u->id);
        const std::string name = "order group " + u->id + (g ? " for " + g->event : "");
        if (u->event_type == "triggered") {
            if (g) g->triggered = true;
            triggers_.push_back(name + (g ? "" : " (not the engine's)") + " triggered");
        } else if (u->event_type == "reset") {
            if (g) g->triggered = false;
        } else if (u->event_type == "deleted") {
            if (g) forget_group(u->id);
        } else if (u->event_type == "created" || u->event_type == "limit_updated") {
            if (g && u->limit_e2) g->limit_e2 = u->limit_e2;
            if (u->limit_e2) return name + " " + u->event_type + ", limit " + money::count_str(u->limit_e2) + gap;
        }
        return name + " " + u->event_type + gap;
    }
    return "";
}

GroupInfo* AccountState::find_group(const std::string& id) {
    for (auto& [event, g] : groups_)
        if (g.id == id) return &g;
    return nullptr;
}

void AccountState::add_group(const std::string& event, const OrderGroup& g) {
    groups_[event] = GroupInfo{g.id, event, g.limit_e2, g.exchange_index, g.triggered};
}

const GroupInfo* AccountState::group_for(const std::string& event) const {
    auto it = groups_.find(event);
    return it == groups_.end() ? nullptr : &it->second;
}

void AccountState::forget_group(const std::string& id) {
    std::erase_if(groups_, [&](const auto& kv) { return kv.second.id == id; });
}

void AccountState::set_groups(const std::vector<OrderGroup>& kalshi) {
    group_gap_ = false;
    for (const auto& k : kalshi) {
        GroupInfo* g = find_group(k.id);
        if (!g) continue;
        if (k.triggered && !g->triggered) triggers_.push_back("order group " + g->id + " for " + g->event + " found triggered by the check");
        g->triggered = k.triggered;
    }
}

void AccountState::set_positions(const std::vector<PositionUpdate>& p) {
    positions_.clear();
    for (const auto& x : p) positions_[x.ticker] = x;
}

std::map<std::string, int64_t> AccountState::journal_positions() const {
    std::map<std::string, int64_t> net;
    for (const auto& [cid, o] : ledger_.orders().all())
        if (o.filled_e2) net[o.intent.ticker] += (o.intent.side == Buy::Yes ? 1 : -1) * o.filled_e2;
    return net;
}

std::vector<std::string> AccountState::compare(int64_t now_s) const {
    std::vector<std::string> out;
    const auto journal = journal_positions();
    auto open = [&](const std::string& ticker) {
        const int64_t close = event_close_s(ticker);
        return close == 0 || close > now_s;
    };
    std::set<std::string> tickers;
    for (const auto& [t, n] : journal) tickers.insert(t);
    for (const auto& [t, p] : positions_) tickers.insert(t);
    for (const auto& t : tickers) {
        if (!open(t)) continue;
        auto k = positions_.find(t);
        auto j = journal.find(t);
        const int64_t kalshi = k == positions_.end() ? 0 : k->second.position_e2, ours = j == journal.end() ? 0 : j->second;
        if (kalshi != ours)
            out.push_back(t + ": Kalshi has " + money::count_str(kalshi) + " contracts (YES positive), the journal " + money::count_str(ours));
    }
    for (const auto& [cid, o] : ledger_.orders().all())
        if (open(o.intent.ticker) && o.fill_sum_e2 != o.filled_e2)
            out.push_back("order " + cid + ": Kalshi reported " + money::count_str(o.filled_e2) + " filled, but recorded fills add up to " +
                          money::count_str(o.fill_sum_e2));
    return out;
}
