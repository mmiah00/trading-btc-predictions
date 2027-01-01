#pragma once
// Our orders plus a journal on disk (Trading Mechanism Section 6). Every change is written and flushed before it is
// applied, and the journal is replayed through the same code at start, so a crash loses nothing that was acted on.
// One JSON object per line, for example {"ns":..,"k":"sent","cid":"e-..."}.
#include "orders.hpp"
#include "stops.hpp"
#include <map>
#include <optional>
#include <string>

class Ledger {
public:
    explicit Ledger(const std::string& path);   // opens or creates the journal, and replays it
    ~Ledger();
    Ledger(const Ledger&) = delete;
    Ledger& operator=(const Ledger&) = delete;

    // As in Orders. Each returns what Orders returned: false is an anomaly.
    bool add(const Intent& i, int64_t ns);
    bool sent(const std::string& cid, int64_t ns);
    bool unknown(const std::string& cid, int64_t ns);
    bool created(const std::string& cid, const std::string& order_id, int64_t fill_e2, int64_t remaining_e2, int64_t ns);
    bool rejected(const std::string& cid, const std::string& code, int64_t ns);
    bool missing(const std::string& cid, int64_t ns);
    bool cancel_sent(const std::string& cid, int64_t ns);
    bool status(const std::string& order_id, const std::string& cid, const std::string& st, int64_t fill_e2, int64_t remaining_e2,
                int64_t kalshi_ms, int64_t ns);
    bool fill(const std::string& trade_id, const std::string& order_id, const std::string& cid, int64_t count_e2, int64_t fee_e4, int64_t ns);
    void settled(const std::string& event, int64_t ns);
    // One strategy's realized result on an event once it has settled (stops.hpp). The first one recorded for an event
    // and strategy stands: false if it already had one. Journals from before there were two strategies have no
    // strategy in their result lines; those were E9-M's.
    bool result(const std::string& event, const std::string& strategy, const EventResult& r, int64_t ns);
    const Results& results() const { return results_; }
    size_t result_count() const { return result_count_; }   // results recorded, every event's and strategy's
    // A reading of a shard's cash that Kalshi's records explained (reconcile.hpp), or the first one, or one the owner
    // accepted: the next cash check starts from the latest. `why` says which.
    void cash(int64_t shard, int64_t ms, int64_t cash_e6, const std::string& why, int64_t ns);
    // The latest reading for `shard`: its time (ms) and cash (micro-dollars).
    std::optional<std::pair<int64_t, int64_t>> cash_base(int64_t shard) const;
    // The account's balance that the test's sizes, limits and stops are shares of (plan Decision 95), in cents: written
    // once, at the test's first start, and the same after every restart. The first one recorded stands: false if the
    // journal already has one.
    bool basis(int64_t cents, const std::string& why, int64_t ns);
    std::optional<int64_t> basis_cents() const { return basis_; }
    // When set, an event on which our orders filled is forgotten (sync_orders) only once its result is recorded, so the
    // loss stops never miss one. The quoting engine sets it; tools that never record results leave it off.
    void keep_until_result(bool on) { keep_until_result_ = on; }
    bool keeps_until_result() const { return keep_until_result_; }

    const Orders& orders() const { return orders_; }
    size_t replayed() const { return replayed_; }
    size_t skipped() const { return skipped_; }     // unreadable lines: cut short by a crash, so never acted on

private:
    bool record(const std::string& line);   // write, flush to disk, then apply
    bool apply(const std::string& line);
    Orders orders_;
    Results results_;   // by event, then strategy
    size_t result_count_ = 0;
    std::map<int64_t, std::pair<int64_t, int64_t>> cash_;   // by shard: ms, cash
    std::optional<int64_t> basis_;
    bool keep_until_result_ = false;
    int fd_ = -1;
    size_t replayed_ = 0, skipped_ = 0;
};
