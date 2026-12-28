#pragma once
// When the engine may place orders, and when resting orders must go (plan Section 6.12, Trading Mechanism Section 8).
#include <cstdint>
#include <string>
#include <vector>

struct Window {
    bool open_orders = false;   // new orders and amendments allowed
    bool keep_resting = false;  // resting orders may stay on the book
    std::string why;            // the reason when something is not allowed
};

struct ScheduleConfig {
    int lead_s = 3600;          // trade only in the last hour before settlement (Decision 4)
    int final_s = 60;           // the averaging window: shadow only until E3 passes
    int final_margin_s = 15;    // stop and cancel this long before the window, for network delay
    int pause_margin_s = 60;    // treat this much either side of Kalshi's Thursday pause as paused
};

// New York local time for a UTC second: day of week (0 = Sunday) and seconds since local midnight.
struct NyTime { int wday; int seconds; int year; unsigned month, day; };
NyTime ny_time(int64_t utc_s);
// A New York wall-clock time ("2026-01-14", "08:30") as UTC seconds.
int64_t ny_to_utc(const std::string& date, const std::string& hhmm);
// Settlement time of a KXBTCD event from its ticker (or a market's): KXBTCD-26DEC2718 settles at 6 p.m. New York time
// on December 27, 2026. 0 if the ticker can't be read.
int64_t event_close_s(const std::string& ticker);

// Release times (UTC seconds) from research/calendar/releases.csv, leaving out cancelled ones.
std::vector<int64_t> load_releases(const std::string& csv_path);

class Schedule {
public:
    Schedule(std::vector<int64_t> releases, ScheduleConfig cfg = {});
    // open_s: the market's open time; close_s: its settlement time.
    Window at(int64_t now_s, int64_t open_s, int64_t close_s) const;
    bool thursday_pause(int64_t now_s) const;
    bool release_hour(int64_t close_s) const;   // a scheduled release in the hour before close_s (Decision 70)
    int64_t calendar_end() const { return releases_.empty() ? 0 : releases_.back(); }

private:
    std::vector<int64_t> releases_;
    ScheduleConfig cfg_;
};
