#pragma once
// Follows one of the recorder's streams as it is written (recorder/README.md, "Data format"):
//   <data>/<stream>/<UTC date>/<stream>_<start time>[_n].jsonl.zst
// The file being written ends in ".part" and is flushed every 5 seconds, so its last zstd frame is incomplete: it is
// read as far as it has been flushed, and again as it grows. The recorder finishes a file (final flush, then rename)
// before it opens the next, so once a newer file exists the current one is complete. A file cut off by a crash is
// renamed "<base>.crashed.jsonl.zst" and stays readable up to its last flush. Names sort in time order.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct ZSTD_DCtx_s;

class StreamTail {
public:
    using OnLine = std::function<void(int64_t recv_ns, std::string_view line)>;

    StreamTail(std::string data_dir, std::string stream);
    ~StreamTail();
    StreamTail(const StreamTail&) = delete;
    StreamTail& operator=(const StreamTail&) = delete;

    // Starts with the file that covers `from_ms` (the last one starting at or before it), or the first one after it.
    // Lines received before `from_ms` are skipped without being handed on.
    void start_at(int64_t from_ms);

    // Hands on every complete line received at or before `until_ns`, in order. A line received later waits for a
    // later call, which is how a replay of old files keeps to its own clock. Returns the number handed on.
    size_t poll(int64_t until_ns, const OnLine& on_line);

    const std::string& stream() const { return stream_; }
    const std::string& current_file() const { return path_; }

    // Every file of the stream, in time order (exposed for tests).
    std::vector<std::string> files() const;

private:
    bool open_after(const std::string& previous);  // the next file in time order, if there is one
    void close_file();
    bool deliver(int64_t until_ns, const OnLine& on_line, size_t& handed);

    std::string data_dir_, stream_, path_;
    std::FILE* f_ = nullptr;
    ZSTD_DCtx_s* z_ = nullptr;
    std::string text_;     // decompressed and not yet handed on
    size_t pos_ = 0;       // start of the first line in text_ not yet handed on
    int64_t skip_before_ns_ = 0;
    std::vector<char> in_, out_;
};

// The receive time at the start of a recorder line ({"r":<ns>,...}); -1 if it doesn't start that way.
int64_t line_recv_ns(std::string_view line);
