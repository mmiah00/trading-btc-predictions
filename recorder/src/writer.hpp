#pragma once
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Writes every message to <data_dir>/<stream>/<YYYY-MM-DD>/<stream>_<start>.jsonl.zst,
// one JSON object per line: {"r":<receive time, ns>,"c":<connection number>,"d":<raw message>}.
// Files roll each UTC hour. A file being written ends in .part. Compression and disk
// access happen on a separate thread so they never delay receive timestamps.
class Writer {
public:
    explicit Writer(std::filesystem::path dir);
    ~Writer();

    // Thread-safe. `raw` must be valid JSON.
    void write(const char* stream, int64_t recv_ns, uint64_t conn, std::string raw);
    // Recorder's own log: connects, disconnects, gaps, clock offset.
    void event(const std::string& kind, const std::string& feed, uint64_t conn, const std::string& detail_json = "null");
    // Drains the queue and closes all files.
    void close();

    std::map<std::string, uint64_t> take_counts();
    bool failed() const { return failed_; }

private:
    struct Item { const char* stream; int64_t recv_ns; uint64_t conn; std::string raw; };
    struct File;
    void run();
    void put(const Item&);

    std::filesystem::path dir_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<Item> queue_;
    size_t queued_bytes_ = 0;
    uint64_t dropped_ = 0;
    bool stop_ = false;
    std::atomic<bool> failed_{false};
    std::map<std::string, uint64_t> counts_;
    std::map<std::string, std::unique_ptr<File>> files_;  // writer thread only
    std::thread thread_;
};
