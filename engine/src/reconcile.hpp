#pragma once
// The cash check (plan Section 12, "Unattended trading": reconcile at every start and daily; TRADING-MECHANISM Section
// 6). Pure: Kalshi's records go in, and out comes whether they explain the cash on the engine's shard.
//
// Between two readings of the shard's cash, every change must be one of Kalshi's own records on that shard:
//   fills         each one pays the price of the side it gave, times the contracts, plus its fee
//   settlements   each one pays $1 a contract on the side that won (Kalshi's revenue)
//   transfers     cash moved to or from the shard (complete ones only)
// to within $0.0001, the smallest amount Kalshi keeps. Deposits and withdrawals land on shard 0, not KXBTCD's shard 2.
//
// Also, each settled event the journal recorded a result for (stops.hpp) must have made the same in Kalshi's
// settlement records: revenue less what its contracts cost and their fees.
//
// It assumes fills only open positions, as E9-M's do (one contract per event, held to settlement). A fill that closes
// one is paid differently, so it would show as a difference: the account isn't E9-M's alone, which stops trading anyway.
// The cash is read only when nothing rests, so no cash is held back for orders on the book.
#include "kalshi_json.hpp"
#include "stops.hpp"
#include <map>
#include <string>
#include <vector>

// One reading of a shard's cash.
struct CashBase {
    int64_t ms = 0;
    int64_t cash_e6 = 0;   // dollars x 1,000,000
};

struct CashCheck {
    int64_t expected_e6 = 0, actual_e6 = 0;
    int64_t fills_e6 = 0, settlements_e6 = 0, transfers_e6 = 0;
    int fills = 0, settlements = 0, transfers = 0;
    std::vector<std::string> problems;   // empty when Kalshi's records explain everything
    bool ok() const { return problems.empty(); }
};

// What a fill did to cash: minus the price of the side it gave, times the contracts, minus its fee.
int64_t fill_cash_e6(const FillUpdate& f);

// Kalshi's records after base.ms and up to now_ms, on `shard`, against the cash read at now_ms.
CashCheck reconcile_cash(const CashBase& base, int64_t now_ms, int64_t cash_e6, int64_t shard, const std::vector<FillUpdate>& fills,
                         const std::vector<Settlement>& settlements, const std::vector<Transfer>& transfers,
                         const std::map<std::string, EventResult>& results, int64_t tolerance_e6 = 100);

// One line for the log: "cash on shard 2 $26.2814 = $26.1714 then + fills -$0.8900 (1) + ...".
std::string cash_summary(const CashCheck& c, const CashBase& base, int64_t shard);
// "$26.2814", "-$0.8900": micro-dollars to four places.
std::string dollars4(int64_t e6);
