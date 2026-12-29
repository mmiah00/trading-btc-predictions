#pragma once
// What the account holds, kept from Kalshi's private WebSocket channels (TRADING-MECHANISM Section 6):
//   user_orders        order updates, into the journal (Ledger)
//   fill               fills, into the journal; one seen twice counts once
//   market_positions   each market's position, into a table
//   order_group_updates  the engine's order groups (one per event): created, triggered, reset, deleted
// Pure: the network side (account.hpp) hands it messages and REST replies, so it can be tested without Kalshi.
//
// These channels carry no sequence numbers, and their subscriptions end with the connection, so a missed message
// can't be seen in the stream itself. The network side therefore checks the journal against Kalshi's REST records
// after every connect and every minute; `compare` is that check. Activity on the account that isn't the engine's
// (orders placed by hand, say) is noted too: the engine should not trade an account it doesn't fully know.
//
// A triggered order group means more contracts filled on one event, within seconds, than the engine ever means to
// hold, so something is wrong: every trigger is kept, and the account stays unfit to trade until a person restarts
// the engine (Plan Decision 48), even if the group is reset.
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include <map>
#include <string>
#include <vector>

// One of the engine's order groups: the one for `event`.
struct GroupInfo {
    std::string id, event;
    int64_t limit_e2 = 0, exchange_index = 0;
    bool triggered = false;   // Kalshi's current state; a reset clears it, but not triggers()
};

class AccountState {
public:
    static constexpr size_t kChannels = 4;

    explicit AccountState(Ledger& ledger) : ledger_(ledger) {}

    // The commands to send on each new connection: one subscribe per channel, ids 1 to 4.
    static std::vector<std::string> subscribe_commands();

    // One WebSocket message. Returns a line describing it for the log, or "" for messages of no interest.
    std::string on_message(const std::string& msg, int64_t ns);
    // The connection ended: subscriptions with it.
    void on_disconnect();
    // All four channels acknowledged on this connection.
    bool subscribed() const { return sids_.size() == kChannels; }
    // An error Kalshi sent for a command (a key without trading rights gets code 9 on these channels).
    const std::string& last_error() const { return last_error_; }

    // Kalshi's positions from REST replace the table.
    void set_positions(const std::vector<PositionUpdate>& p);
    const std::map<std::string, PositionUpdate>& positions() const { return positions_; }

    // What the journal says each market's position is: YES contracts bought on our orders minus NO.
    std::map<std::string, int64_t> journal_positions() const;
    // Differences between Kalshi's positions and the journal's, and orders whose recorded fills don't add up to what
    // Kalshi reported, one line each; empty when everything agrees. Markets whose event closed before `now_s` are
    // left out: Kalshi stops listing them as unsettled at settlement, and the journal forgets them later.
    std::vector<std::string> compare(int64_t now_s) const;

    // The engine's order groups, by event.
    void add_group(const std::string& event, const OrderGroup& g);
    const GroupInfo* group_for(const std::string& event) const;
    void forget_group(const std::string& id);
    const std::map<std::string, GroupInfo>& groups() const { return groups_; }
    // Kalshi's list of groups from REST: a trigger the stream missed is found here. Groups missing from the list are
    // left alone, since Kalshi's reads can lag a moment behind a create.
    void set_groups(const std::vector<OrderGroup>& kalshi);
    // Every trigger seen since the start, ours or not, one line each.
    const std::vector<std::string>& triggers() const { return triggers_; }
    // order_group_updates skipped a sequence number since the last set_groups: check with REST.
    bool group_gap() const { return group_gap_; }

    // Orders and fills on the account that aren't in the journal, one line each, since the last clear.
    const std::vector<std::string>& foreign() const { return foreign_; }
    void clear_foreign() { foreign_.clear(); }

    // Messages applied, by kind, for the log and the tests.
    int orders_seen() const { return orders_seen_; }
    int fills_seen() const { return fills_seen_; }
    int positions_seen() const { return positions_seen_; }
    int group_updates_seen() const { return group_updates_seen_; }

private:
    Ledger& ledger_;
    std::map<std::string, int64_t> sids_;   // channel -> subscription id, on this connection
    std::map<std::string, PositionUpdate> positions_;
    std::vector<std::string> foreign_;
    std::map<std::string, GroupInfo> groups_;   // by event
    std::vector<std::string> triggers_;
    std::map<int64_t, int64_t> last_seq_;       // order_group_updates: sid -> last sequence number
    bool group_gap_ = false;
    std::string last_error_;
    int orders_seen_ = 0, fills_seen_ = 0, positions_seen_ = 0, group_updates_seen_ = 0;
    GroupInfo* find_group(const std::string& id);
};
