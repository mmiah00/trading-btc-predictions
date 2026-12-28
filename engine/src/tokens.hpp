#pragma once
// Kalshi's write budget, tracked locally so the engine never spends it all on new orders (Trading Mechanism Section 5).
// Basic tier: 100 tokens a second; creating an order costs 10 and a cancel 2. The last `reserve` tokens are kept
// for cancels, so the kill switch always has budget.
#include <algorithm>
#include <cstdint>

class TokenBucket {
public:
    TokenBucket(double per_sec = 100, double capacity = 100, double reserve = 20)
        : rate_(per_sec), cap_(capacity), reserve_(reserve), level_(capacity) {}
    bool take(double cost, bool cancel, int64_t now_ns) {
        refill(now_ns);
        double floor = cancel ? 0 : reserve_;
        if (level_ - cost < floor) return false;
        level_ -= cost;
        return true;
    }
    double level(int64_t now_ns) { refill(now_ns); return level_; }
    // After a 429 from Kalshi, assume the bucket is empty.
    void drain(int64_t now_ns) { refill(now_ns); level_ = 0; }

private:
    void refill(int64_t now_ns) {
        if (last_ns_ && now_ns > last_ns_) level_ = std::min(cap_, level_ + rate_ * double(now_ns - last_ns_) / 1e9);   // never backwards
        last_ns_ = std::max(last_ns_, now_ns);
    }
    double rate_, cap_, reserve_, level_;
    int64_t last_ns_ = 0;
};

namespace cost {
constexpr double create = 10, cancel = 2, cancel_all = 2;
}
