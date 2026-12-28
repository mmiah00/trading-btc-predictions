#include "money.hpp"

namespace money {

std::optional<int64_t> parse(std::string_view s, int decimals) {
    if (s.empty() || decimals < 0 || decimals > 8) return std::nullopt;
    size_t i = 0;
    bool neg = false;
    if (s[0] == '-' || s[0] == '+') { neg = s[0] == '-'; i = 1; }
    int64_t whole = 0, frac = 0;
    int n = 0;
    bool digits = false;
    for (; i < s.size() && s[i] != '.'; ++i) {
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
        whole = whole * 10 + (s[i] - '0');
        digits = true;
        if (whole > 1'000'000'000'000) return std::nullopt;
    }
    if (i < s.size()) {
        for (++i; i < s.size(); ++i) {
            if (s[i] < '0' || s[i] > '9') return std::nullopt;
            digits = true;
            if (n == decimals) {
                if (s[i] != '0') return std::nullopt;   // finer than the unit: refuse rather than round
                continue;
            }
            frac = frac * 10 + (s[i] - '0');
            ++n;
        }
    }
    if (!digits) return std::nullopt;
    int64_t scale = 1;
    for (int k = 0; k < decimals; ++k) scale *= 10;
    for (; n < decimals; ++n) frac *= 10;
    int64_t v = whole * scale + frac;
    return neg ? -v : v;
}

std::string format(int64_t v, int decimals) {
    int64_t scale = 1;
    for (int k = 0; k < decimals; ++k) scale *= 10;
    std::string out = v < 0 ? "-" : "";
    uint64_t a = v < 0 ? uint64_t(-(v + 1)) + 1 : uint64_t(v);
    out += std::to_string(a / scale);
    if (decimals) {
        std::string f = std::to_string(a % scale);
        out += '.' + std::string(decimals - f.size(), '0') + f;
    }
    return out;
}

}  // namespace money
