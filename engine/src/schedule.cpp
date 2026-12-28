#include "schedule.hpp"
#include <cstdio>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace ch = std::chrono;

static const ch::time_zone* new_york() {
    static const ch::time_zone* z = ch::locate_zone("America/New_York");
    return z;
}

NyTime ny_time(int64_t utc_s) {
    auto local = new_york()->to_local(ch::sys_seconds{ch::seconds{utc_s}});
    auto day = ch::floor<ch::days>(local);
    ch::year_month_day ymd{day};
    return {int(ch::weekday{day}.c_encoding()), int((local - day).count()), int(ymd.year()), unsigned(ymd.month()), unsigned(ymd.day())};
}

int64_t event_close_s(const std::string& ticker) {
    auto dash = ticker.find('-');
    if (dash == std::string::npos || ticker.size() < dash + 10) return 0;
    std::string t = ticker.substr(dash + 1, 9);   // 26DEC2718
    static const std::string months = "JANFEBMARAPRMAYJUNJULAUGSEPOCTNOVDEC";
    auto m = months.find(t.substr(2, 3));
    auto digits = [&](size_t at) { return std::isdigit((unsigned char)t[at]) && std::isdigit((unsigned char)t[at + 1]); };
    if (m == std::string::npos || m % 3 || !digits(0) || !digits(5) || !digits(7)) return 0;
    if (ticker.size() > dash + 10 && ticker[dash + 10] != '-') return 0;
    int hour = std::stoi(t.substr(7, 2));
    if (hour > 23) return 0;
    char date[16];
    std::snprintf(date, sizeof date, "20%s-%02d-%s", t.substr(0, 2).c_str(), int(m / 3 + 1), t.substr(5, 2).c_str());
    return ny_to_utc(date, t.substr(7, 2) + ":00");
}

int64_t ny_to_utc(const std::string& date, const std::string& hhmm) {
    if (date.size() != 10 || hhmm.size() != 5) throw std::invalid_argument("bad date or time: " + date + " " + hhmm);
    int y = std::stoi(date.substr(0, 4)), m = std::stoi(date.substr(5, 2)), d = std::stoi(date.substr(8, 2));
    int hh = std::stoi(hhmm.substr(0, 2)), mm = std::stoi(hhmm.substr(3, 2));
    auto local = ch::local_days{ch::year{y} / m / d} + ch::hours{hh} + ch::minutes{mm};
    return new_york()->to_sys(local, ch::choose::earliest).time_since_epoch().count();
}

// Splits one CSV line with double-quoted fields.
static std::vector<std::string> csv_fields(const std::string& line) {
    std::vector<std::string> out(1);
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') { out.back() += '"'; ++i; }
            else if (c == '"') quoted = false;
            else out.back() += c;
        } else if (c == '"') quoted = true;
        else if (c == ',') out.emplace_back();
        else if (c != '\r') out.back() += c;
    }
    return out;
}

std::vector<int64_t> load_releases(const std::string& csv_path) {
    std::ifstream in(csv_path);
    if (!in) throw std::runtime_error("cannot open release calendar " + csv_path);
    std::string line;
    std::getline(in, line);
    auto head = csv_fields(line);
    auto col = [&](const std::string& name) {
        auto it = std::find(head.begin(), head.end(), name);
        if (it == head.end()) throw std::runtime_error("release calendar has no column " + name);
        return size_t(it - head.begin());
    };
    size_t date = col("date"), time = col("time_et"), status = col("status");
    std::vector<int64_t> out;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto f = csv_fields(line);
        if (f.size() <= std::max({date, time, status})) throw std::runtime_error("short line in release calendar: " + line);
        if (f[status] == "cancelled") continue;
        out.push_back(ny_to_utc(f[date], f[time]));
    }
    std::sort(out.begin(), out.end());
    return out;
}

Schedule::Schedule(std::vector<int64_t> releases, ScheduleConfig cfg) : releases_(std::move(releases)), cfg_(cfg) {
    std::sort(releases_.begin(), releases_.end());
}

bool Schedule::thursday_pause(int64_t now_s) const {
    // Kalshi pauses trading every Thursday from 3:00 to 5:00 a.m. New York time. The margin is checked on both sides.
    for (int64_t t : {now_s - cfg_.pause_margin_s, now_s, now_s + cfg_.pause_margin_s}) {
        NyTime n = ny_time(t);
        if (n.wday == 4 && n.seconds >= 3 * 3600 && n.seconds < 5 * 3600) return true;
    }
    return false;
}

bool Schedule::release_hour(int64_t close_s) const {
    auto it = std::lower_bound(releases_.begin(), releases_.end(), close_s - 3600);
    return it != releases_.end() && *it < close_s;
}

Window Schedule::at(int64_t now_s, int64_t open_s, int64_t close_s) const {
    if (now_s >= close_s - cfg_.final_s - cfg_.final_margin_s) return {false, false, "final minute: shadow only until E3 passes"};
    if (release_hour(close_s)) return {false, false, "scheduled release in this hour (Decision 70)"};
    if (thursday_pause(now_s)) return {false, true, "Kalshi's Thursday trading pause"};   // orders carry cancel_order_on_pause
    if (now_s < open_s) return {false, false, "market not open yet"};
    if (now_s < close_s - cfg_.lead_s) return {false, false, "more than an hour before settlement"};
    if (calendar_end() && now_s > calendar_end()) return {false, false, "release calendar has run out; add next year's dates"};
    return {true, true, ""};
}
