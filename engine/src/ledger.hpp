#pragma once
// Our orders plus a journal on disk (Trading Mechanism Section 6). Every change is written and flushed before it is
// applied, and the journal is replayed through the same code at start, so a crash loses nothing that was acted on.
// One JSON object per line, for example {"ns":..,"k":"sent","cid":"e-..."}.
#include "orders.hpp"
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

    const Orders& orders() const { return orders_; }
    size_t replayed() const { return replayed_; }
    size_t skipped() const { return skipped_; }     // unreadable lines: cut short by a crash, so never acted on

private:
    bool record(const std::string& line);   // write, flush to disk, then apply
    bool apply(const std::string& line);
    Orders orders_;
    int fd_ = -1;
    size_t replayed_ = 0, skipped_ = 0;
};
