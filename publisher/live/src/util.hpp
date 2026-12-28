#pragma once
// Times are integer milliseconds since 1970, UTC, unless a name says otherwise.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

inline int64_t wall_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// "2026-12-28T17:05:40Z", whole seconds, as the page's schema expects.
inline std::string iso(int64_t ms) {
    std::time_t s = std::time_t(ms >= 0 ? ms / 1000 : (ms - 999) / 1000);
    std::tm t{};
    gmtime_r(&s, &t);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &t);
    return b;
}

// The reverse of iso(); -1 when it isn't that form.
inline int64_t parse_iso(const std::string& s) {
    std::tm t{};
    int consumed = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ%n", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec,
                    &consumed) != 6 || consumed != int(s.size()))
        return -1;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    return int64_t(timegm(&t)) * 1000;
}

// Dollars to the cent, as text.
inline std::string cents(double usd) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f", std::round(usd * 100) / 100);
    return b;
}

inline void log_line(const std::string& s) {
    std::fprintf(stderr, "%s %s\n", iso(wall_ms()).c_str(), s.c_str());
    std::fflush(stderr);
}
