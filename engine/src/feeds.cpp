#include "feeds.hpp"
#include <vector>

RecorderFeeds::RecorderFeeds(const std::string& data_dir)
    : i5_(data_dir, "kalshi_index_5hz"), i1_(data_dir, "kalshi_index"), book_(data_dir, "kalshi_book"),
      list_(data_dir, "kalshi_market_list"), events_(data_dir, "recorder_events") {}

void RecorderFeeds::start(int64_t now_ms) {
    const int64_t hour = now_ms - now_ms % 3'600'000;
    i5_.start_at(now_ms - 120'000);
    i1_.start_at(now_ms - 120'000);
    list_.start_at(now_ms - 30 * 60'000);
    book_.start_at(hour);
    events_.start_at(hour);
    catch_up(now_ms);
}

void RecorderFeeds::catch_up(int64_t now_ms) {
    const int64_t until = now_ms * 1'000'000;
    i5_.poll(until, [&](int64_t r, std::string_view l) { market_.index5(r, l); });
    i1_.poll(until, [&](int64_t r, std::string_view l) { market_.index1(r, l); });
    list_.poll(until, [&](int64_t, std::string_view l) { books_.market_list(l); });
    std::vector<int64_t> gaps;
    events_.poll(until, [&](int64_t r, std::string_view l) {
        if (recorder_book_gap(l)) gaps.push_back(r);
    });
    size_t g = 0;
    book_.poll(until, [&](int64_t r, std::string_view l) {
        for (; g < gaps.size() && gaps[g] <= r; ++g) books_.lost();
        books_.book(l);
    });
    for (; g < gaps.size(); ++g) books_.lost();
}
