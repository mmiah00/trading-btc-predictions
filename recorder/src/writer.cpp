#include "writer.hpp"
#include "util.hpp"
#include <algorithm>
#include <stdexcept>
#include <unistd.h>
#include <utility>
#include <zstd.h>

namespace fs = std::filesystem;
namespace {
constexpr int64_t kSec = 1'000'000'000;
constexpr int64_t kHour = 3600 * kSec;
constexpr size_t kMaxQueueBytes = 200u << 20;
}

struct Writer::File {
    fs::path part, final_path;
    FILE* f = nullptr;
    ZSTD_CCtx* z = nullptr;
    int64_t hour = 0, last_flush = 0, last_frame = 0;
    bool dirty = false, in_frame = false;
    std::string line;
    std::vector<char> out = std::vector<char>(ZSTD_CStreamOutSize());

    File(const fs::path& dir, const std::string& stream, int64_t ns) {
        hour = ns / kHour;
        last_flush = last_frame = now_ns();
        fs::path d = dir / stream / utc_format(ns, "%Y-%m-%d");
        fs::create_directories(d);
        std::string base = stream + "_" + utc_format(ns, "%Y%m%dT%H%M%SZ");
        final_path = d / (base + ".jsonl.zst");
        for (int i = 1; fs::exists(final_path) || fs::exists(final_path.string() + ".part"); ++i)
            final_path = d / (base + "_" + std::to_string(i) + ".jsonl.zst");
        part = final_path.string() + ".part";
        f = std::fopen(part.c_str(), "wb");
        if (!f) throw std::runtime_error("cannot open " + part.string());
        z = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(z, ZSTD_c_compressionLevel, 3);
        ZSTD_CCtx_setParameter(z, ZSTD_c_checksumFlag, 1);
    }
    ~File() {
        if (z) ZSTD_freeCCtx(z);
        if (f) std::fclose(f);
    }
    void feed(const char* p, size_t n, ZSTD_EndDirective mode) {
        ZSTD_inBuffer in{p, n, 0};
        for (;;) {
            ZSTD_outBuffer o{out.data(), out.size(), 0};
            size_t rem = ZSTD_compressStream2(z, &o, &in, mode);
            if (ZSTD_isError(rem)) throw std::runtime_error(std::string("zstd: ") + ZSTD_getErrorName(rem));
            if (o.pos && std::fwrite(out.data(), 1, o.pos, f) != o.pos)
                throw std::runtime_error("write failed (disk full?): " + part.string());
            if (mode == ZSTD_e_continue ? in.pos == in.size : rem == 0) break;
        }
        if (n) dirty = in_frame = true;
    }
    void to_disk() {
        if (std::fflush(f) != 0) throw std::runtime_error("flush failed (disk full?): " + part.string());
    }
    // Flush every 5 s; end the compression frame every 60 s so a crash loses little.
    void tick(int64_t t) {
        if (in_frame && t - last_frame > 60 * kSec) {
            feed(nullptr, 0, ZSTD_e_end);
            to_disk();
            in_frame = dirty = false;
            last_frame = last_flush = t;
        } else if (dirty && t - last_flush > 5 * kSec) {
            feed(nullptr, 0, ZSTD_e_flush);
            to_disk();
            dirty = false;
            last_flush = t;
        }
    }
    void finish() {
        if (in_frame) feed(nullptr, 0, ZSTD_e_end);
        to_disk();
        fsync(fileno(f));
        int rc = std::fclose(f);
        f = nullptr;
        if (rc != 0) throw std::runtime_error("close failed: " + part.string());
        fs::rename(part, final_path);
    }
};

Writer::Writer(fs::path dir) : dir_(std::move(dir)) {
    fs::create_directories(dir_);
    // Files left by a crash stay readable up to their last flush; mark them.
    std::vector<fs::path> stale;
    for (auto& e : fs::recursive_directory_iterator(dir_))
        if (e.is_regular_file() && e.path().extension() == ".part") stale.push_back(e.path());
    for (auto& p : stale) {
        std::string s = p.string();
        s = s.substr(0, s.size() - std::string(".jsonl.zst.part").size()) + ".crashed.jsonl.zst";
        fs::rename(p, s);
        log_line("recovered unfinished file: " + s);
    }
    thread_ = std::thread([this] { run(); });
}

Writer::~Writer() { close(); }

void Writer::write(const char* stream, int64_t recv_ns, uint64_t conn, std::string raw) {
    {
        std::lock_guard lk(mu_);
        if (queued_bytes_ + raw.size() > kMaxQueueBytes) { ++dropped_; return; }
        queued_bytes_ += raw.size();
        ++counts_[stream];
        queue_.push_back({stream, recv_ns, conn, std::move(raw)});
    }
    cv_.notify_one();
}

void Writer::event(const std::string& kind, const std::string& feed, uint64_t conn, const std::string& detail) {
    write("recorder_events", now_ns(), conn,
          "{\"kind\":" + json_quote(kind) + ",\"feed\":" + json_quote(feed) + ",\"detail\":" + detail + "}");
}

std::map<std::string, uint64_t> Writer::take_counts() {
    std::lock_guard lk(mu_);
    return std::exchange(counts_, {});
}

void Writer::close() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();
}

void Writer::put(const Item& it) {
    auto& f = files_[it.stream];
    if (f && it.recv_ns / kHour > f->hour) { f->finish(); f.reset(); }
    if (!f) f = std::make_unique<File>(dir_, it.stream, it.recv_ns);
    auto& l = f->line;
    l = "{\"r\":" + std::to_string(it.recv_ns) + ",\"c\":" + std::to_string(it.conn) + ",\"d\":";
    size_t start = l.size();
    l += it.raw;
    // Raw newlines are only legal between JSON tokens, so blanking them is safe.
    std::replace(l.begin() + start, l.end(), '\n', ' ');
    l += "}\n";
    f->feed(l.data(), l.size(), ZSTD_e_continue);
}

void Writer::run() {
    std::vector<Item> batch;
    try {
        for (;;) {
            bool stopping;
            uint64_t dropped;
            {
                std::unique_lock lk(mu_);
                cv_.wait_for(lk, std::chrono::seconds(1), [&] { return stop_ || !queue_.empty(); });
                batch.swap(queue_);
                queued_bytes_ = 0;
                stopping = stop_;
                dropped = std::exchange(dropped_, 0);
            }
            for (auto& it : batch) put(it);
            batch.clear();
            if (dropped) {
                log_line("ERROR: disk too slow, dropped " + std::to_string(dropped) + " messages");
                put({"recorder_events", now_ns(), 0,
                     "{\"kind\":\"dropped\",\"feed\":\"writer\",\"detail\":" + std::to_string(dropped) + "}"});
            }
            int64_t t = now_ns();
            for (auto& [_, f] : files_) if (f) f->tick(t);
            if (stopping) {
                std::lock_guard lk(mu_);
                if (queue_.empty()) break;
            }
        }
        for (auto& [_, f] : files_) if (f) f->finish();
        files_.clear();
    } catch (const std::exception& e) {
        log_line(std::string("FATAL writer: ") + e.what());
        failed_ = true;
    }
}
