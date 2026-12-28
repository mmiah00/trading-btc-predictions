#pragma once
// The model tape (plan Decision 21): what the engine believed, once a second, for the event settling next. It is
// what E9-M's markouts are measured against (Section 11) and what live results are compared with.
//
// Lines use the recorder's format, {"r": written ns, "c": 0, "d": {...}}, in hourly zstd files
//   <dir>/engine_tape/<UTC date>/engine_tape_<start>.jsonl.zst
// written as the recorder writes its own (".part" while open, flushed every 5 seconds, a frame ended every minute,
// renamed when the hour ends), so the publisher's StreamTail and the research tools can read them.
//
// "d" holds:
//   t, settles        the moment priced and the settlement (ms since 1970, UTC); tau: seconds left
//   event, status, why
//   center, center_age_ms, prints, prints_sum     the relayed index and the settlement window's prints so far
//   model             the forecast used: version, made, tau, variance, scale, nu, release
//   mean, sd, width   the settlement average's distribution (width = sd x scale)
//   books             trusted (markets with a trusted book), markets, age_ms (since the newest book message)
//   strikes           those still open (pricer.hpp, worth_logging): strike, p1, and the best YES bid and ask with
//                     sizes in contracts where that side has orders; "book": false where the book isn't trusted
#include "pricer.hpp"
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct ZSTD_CCtx_s;

std::string tape_line(const Snapshot& s, int64_t written_ns);

class TapeWriter {
public:
    // Marks any ".part" left by a crash as ".crashed.jsonl.zst", as the recorder does.
    explicit TapeWriter(std::string dir);
    ~TapeWriter();
    TapeWriter(const TapeWriter&) = delete;
    TapeWriter& operator=(const TapeWriter&) = delete;

    // Writes one line at `now_ns`, starting a new file when the UTC hour changes.
    void write(int64_t now_ns, const std::string& line);
    // Flushes after 5 seconds and ends the frame after 60, so a crash loses little. Call often.
    void tick(int64_t now_ns);
    // Ends the current file and renames it.
    void finish();

    const std::string& current_file() const { return final_; }
    uint64_t lines() const { return lines_; }

private:
    void open(int64_t now_ns);
    void feed(const char* p, size_t n, int mode);

    std::string dir_, part_, final_;
    std::FILE* f_ = nullptr;
    ZSTD_CCtx_s* z_ = nullptr;
    std::vector<char> out_;
    int64_t hour_ = -1, last_flush_ns_ = 0, last_frame_ns_ = 0;
    bool dirty_ = false, in_frame_ = false;
    uint64_t lines_ = 0;
};
