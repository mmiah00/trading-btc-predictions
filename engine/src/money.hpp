#pragma once
// Money without floats. Kalshi sends prices as dollar strings ("0.5600") and counts as strings with two decimals
// ("1.00"). Here prices are integer 1/10,000 dollars (_e4) and counts integer 1/100 contracts (_e2), the same
// units the research tables use.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace money {

// "0.56" -> 5600 with decimals = 4; "-3.00" -> -300 with decimals = 2. Extra digits are accepted only if they are zeros.
std::optional<int64_t> parse(std::string_view s, int decimals);
// 5600, 4 -> "0.5600"; -300, 2 -> "-3.00".
std::string format(int64_t v, int decimals);

inline std::optional<int64_t> price_e4(std::string_view s) { return parse(s, 4); }
inline std::optional<int64_t> count_e2(std::string_view s) { return parse(s, 2); }
inline std::string price_str(int64_t e4) { return format(e4, 4); }
inline std::string count_str(int64_t e2) { return format(e2, 2); }

// Kalshi's taker fee on one order, in cents: 7% of count x p x (1 - p), rounded up to the cent (plan Section 3.3).
// p is the price of the side bought; the fee is the same for p and 1 - p. KXBTCD charges no maker fee.
inline int64_t taker_fee_cents(int64_t price_e4, int64_t count_e2) {
    // 0.07 x (count_e2 / 100) x (p / 1e4) x ((1e4 - p) / 1e4) dollars = num / 1e12 dollars = num / 1e10 cents.
    __int128 num = (__int128)7 * count_e2 * price_e4 * (10000 - price_e4);
    const __int128 den = 10'000'000'000;
    return int64_t((num + den - 1) / den);
}

// The fee a direct member actually pays (docs.kalshi.com, Fee Rounding): balances are kept to $0.0001, so a fill's fee
// is 0.07 x contracts x p x (1 - p) rounded up to $0.0001, and any overpayment within an order is refunded.
// In units of $0.0001. taker_fee_cents above rounds up to the cent: an upper bound, kept for the risk limits.
inline int64_t taker_fee_e4(int64_t price_e4, int64_t count_e2) {
    __int128 num = __int128(7) * count_e2 * price_e4 * (10000 - price_e4);
    const __int128 den = 100'000'000;
    return int64_t((num + den - 1) / den);
}

}  // namespace money
