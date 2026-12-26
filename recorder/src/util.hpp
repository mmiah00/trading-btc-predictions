#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>

inline int64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

inline std::string utc_format(int64_t ns, const char* fmt) {
    time_t s = ns / 1'000'000'000;
    tm t{};
    gmtime_r(&s, &t);
    char buf[64];
    strftime(buf, sizeof buf, fmt, &t);
    return buf;
}

inline void log_line(const std::string& s) {
    std::fprintf(stderr, "%s %s\n", utc_format(now_ns(), "%Y-%m-%dT%H:%M:%SZ").c_str(), s.c_str());
}

inline std::string json_quote(std::string_view s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + '"';
}
