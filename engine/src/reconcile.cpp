#include "reconcile.hpp"
#include "money.hpp"
#include <cstdlib>

int64_t fill_cash_e6(const FillUpdate& f) {
    const int64_t price_e4 = f.outcome_side == "no" ? f.no_price_e4 : f.yes_price_e4;
    return -price_e4 * f.count_e2 - f.fee_e6;   // dollars x 1e4 times contracts x 1e2
}

std::string dollars4(int64_t e6) {
    const int64_t a = e6 < 0 ? -e6 : e6;
    const int64_t e4 = (a + 50) / 100;
    return std::string(e6 < 0 && e4 ? "-$" : "$") + money::format(e4, 4);
}

CashCheck reconcile_cash(const CashBase& base, int64_t now_ms, int64_t cash_e6, int64_t shard, const std::vector<FillUpdate>& fills,
                         const std::vector<Settlement>& settlements, const std::vector<Transfer>& transfers,
                         const Results& results, int64_t tolerance_e6) {
    CashCheck c;
    c.actual_e6 = cash_e6;
    auto in_window = [&](int64_t ms) { return ms > base.ms && ms <= now_ms; };
    for (const FillUpdate& f : fills) {
        if (f.exchange_index != shard || !in_window(f.ts_ms)) continue;
        if (f.outcome_side != "yes" && f.outcome_side != "no") {
            c.problems.push_back("fill " + f.trade_id + " on " + f.ticker + " has no side, so its cash can't be counted");
            continue;
        }
        c.fills_e6 += fill_cash_e6(f);
        ++c.fills;
    }
    std::map<std::string, int64_t> made;   // by event: what Kalshi's settlements made
    for (const Settlement& s : settlements) {
        if (s.exchange_index != shard || !in_window(s.settled_ms)) continue;
        c.settlements_e6 += s.revenue_e6;
        ++c.settlements;
        made[s.event] += settlement_pnl_e6(s);
    }
    for (const Transfer& t : transfers) {
        if (t.status != "complete" || !in_window(t.created_ms)) continue;
        const bool in = t.to_shard == shard && t.destination == "event_contract";
        const bool out = t.from_shard == shard && t.source == "event_contract";
        if (in == out) continue;   // another shard's, or a shard to itself
        c.transfers_e6 += in ? t.amount_e6 : -t.amount_e6;
        ++c.transfers;
    }
    c.expected_e6 = base.cash_e6 + c.fills_e6 + c.settlements_e6 + c.transfers_e6;
    if (std::llabs(c.actual_e6 - c.expected_e6) > tolerance_e6)
        c.problems.push_back("cash on shard " + std::to_string(shard) + " is " + dollars4(c.actual_e6) + ", but Kalshi's records explain " +
                             dollars4(c.expected_e6) + ": " + dollars4(c.actual_e6 - c.expected_e6) + " unexplained");
    // The journal's result for an event is its strategies' together: QuoteLoop records them all at once.
    for (const auto& [event, e6] : made) {
        const auto r = results.find(event);
        if (r == results.end()) continue;
        int64_t ours = 0;
        for (const auto& [strategy, x] : r->second) ours += x.pnl_e6;
        if (std::llabs(ours - e6) > tolerance_e6)
            c.problems.push_back(event + ": the journal's result is " + signed_dollars(ours) + ", Kalshi's settlements made " +
                                 signed_dollars(e6));
    }
    return c;
}

std::string cash_summary(const CashCheck& c, const CashBase& base, int64_t shard) {
    return "cash on shard " + std::to_string(shard) + " " + dollars4(c.actual_e6) + " = " + dollars4(base.cash_e6) + " then, fills " +
           dollars4(c.fills_e6) + " (" + std::to_string(c.fills) + "), settlements " + dollars4(c.settlements_e6) + " (" +
           std::to_string(c.settlements) + "), transfers " + dollars4(c.transfers_e6) + " (" + std::to_string(c.transfers) + ")" +
           (c.ok() ? "" : "; expected " + dollars4(c.expected_e6));
}
