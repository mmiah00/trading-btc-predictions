#include "tail.hpp"
#include "util.hpp"
#include <zstd.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <tuple>

namespace fs = std::filesystem;

int64_t line_recv_ns(std::string_view l) {
    constexpr std::string_view head = "{\"r\":";
    if (l.substr(0, head.size()) != head) return -1;
    int64_t v = -1;
    auto r = std::from_chars(l.data() + head.size(), l.data() + l.size(), v);
    return r.ec == std::errc() ? v : -1;
}

namespace {
// Where a file sits in time: its start (from the name) and the number the recorder adds when a name is taken.
struct Key {
    int64_t start_ms = -1;
    int n = 0;
    bool operator<(const Key& o) const { return std::tie(start_ms, n) < std::tie(o.start_ms, o.n); }
    bool operator==(const Key& o) const { return start_ms == o.start_ms && n == o.n; }
};

Key key_of(const std::string& stream, const std::string& name) {
    Key k;
    const size_t at = stream.size() + 1;  // <stream>_YYYYMMDDTHHMMSSZ
    if (name.size() < at + 16 || name.compare(0, at, stream + "_") != 0) return k;
    const std::string t = name.substr(at, 16);
    if (t[8] != 'T' || t[15] != 'Z') return k;
    k.start_ms = parse_iso(t.substr(0, 4) + "-" + t.substr(4, 2) + "-" + t.substr(6, 2) + "T" + t.substr(9, 2) + ":" +
                           t.substr(11, 2) + ":" + t.substr(13, 2) + "Z");
    if (name.size() > at + 16 && name[at + 16] == '_') k.n = std::atoi(name.c_str() + at + 17);
    return k;
}

bool is_data_file(const std::string& name) {
    return name.find(".jsonl.zst") != std::string::npos && name.find(".tmp") == std::string::npos;
}
}  // namespace

StreamTail::StreamTail(std::string data_dir, std::string stream)
    : data_dir_(std::move(data_dir)), stream_(std::move(stream)), in_(ZSTD_DStreamInSize()), out_(ZSTD_DStreamOutSize()) {}

StreamTail::~StreamTail() { close_file(); }

std::vector<std::string> StreamTail::files() const {
    std::vector<std::pair<Key, std::string>> found;
    std::error_code ec;
    const fs::path base = fs::path(data_dir_) / stream_;
    for (auto& day : fs::directory_iterator(base, ec)) {
        if (!day.is_directory()) continue;
        for (auto& f : fs::directory_iterator(day.path(), ec)) {
            const std::string name = f.path().filename().string();
            if (!f.is_regular_file() || !is_data_file(name)) continue;
            Key k = key_of(stream_, name);
            if (k.start_ms >= 0) found.emplace_back(k, f.path().string());
        }
    }
    std::sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.first < b.first || (a.first == b.first && a.second < b.second); });
    std::vector<std::string> out;
    for (auto& [k, p] : found) out.push_back(p);
    return out;
}

void StreamTail::close_file() {
    if (f_) std::fclose(f_);
    if (z_) ZSTD_freeDStream(z_);
    f_ = nullptr;
    z_ = nullptr;
    text_.clear();
    pos_ = 0;
}

void StreamTail::start_at(int64_t from_ms) {
    close_file();
    path_.clear();
    skip_before_ns_ = from_ms * 1'000'000;
    auto all = files();
    if (all.empty()) return;
    std::string pick = all.front();
    for (auto& p : all)
        if (key_of(stream_, fs::path(p).filename().string()).start_ms <= from_ms) pick = p;
    f_ = std::fopen(pick.c_str(), "rb");
    if (!f_) return;
    z_ = ZSTD_createDStream();
    ZSTD_initDStream(z_);
    path_ = pick;
}

bool StreamTail::open_after(const std::string& previous) {
    const Key was = key_of(stream_, fs::path(previous).filename().string());
    for (auto& p : files()) {
        if (!(was < key_of(stream_, fs::path(p).filename().string()))) continue;
        close_file();
        f_ = std::fopen(p.c_str(), "rb");
        if (!f_) return false;
        z_ = ZSTD_createDStream();
        ZSTD_initDStream(z_);
        path_ = p;
        return true;
    }
    return false;
}

bool StreamTail::deliver(int64_t until_ns, const OnLine& on_line, size_t& handed) {
    for (;;) {
        const size_t nl = text_.find('\n', pos_);
        if (nl == std::string::npos) break;
        std::string_view line(text_.data() + pos_, nl - pos_);
        const int64_t r = line_recv_ns(line);
        if (r > until_ns) return false;  // not due yet
        pos_ = nl + 1;
        if (r >= skip_before_ns_ && !line.empty()) {
            on_line(r, line);
            ++handed;
        }
    }
    if (pos_ > (1u << 20)) {
        text_.erase(0, pos_);
        pos_ = 0;
    }
    return true;
}

size_t StreamTail::poll(int64_t until_ns, const OnLine& on_line) {
    size_t handed = 0;
    if (!f_) {
        if (path_.empty()) start_at(skip_before_ns_ / 1'000'000);  // nothing was there at the start; look again
        else if (!open_after(path_)) return 0;
        if (!f_) return 0;
    }
    bool last_look = false;  // a newer file exists: read this one to its end once more, then move on
    for (int guard = 0; guard < 100'000; ++guard) {
        if (!deliver(until_ns, on_line, handed)) return handed;
        const size_t n = std::fread(in_.data(), 1, in_.size(), f_);
        if (n > 0) {
            ZSTD_inBuffer in{in_.data(), n, 0};
            ZSTD_outBuffer out{};
            do {
                out = {out_.data(), out_.size(), 0};
                const size_t r = ZSTD_decompressStream(z_, &out, &in);
                if (ZSTD_isError(r)) {
                    log_line(stream_ + ": unreadable data in " + path_ + " (" + ZSTD_getErrorName(r) + "); moving on");
                    const std::string was = path_;
                    if (!open_after(was)) { close_file(); path_ = was; }
                    return handed;
                }
                text_.append(out_.data(), out.pos);
            } while (in.pos < in.size || out.pos == out.size);
            continue;
        }
        std::clearerr(f_);
        if (!last_look) {
            auto all = files();
            const Key here = key_of(stream_, fs::path(path_).filename().string());
            bool newer = false;
            for (auto& p : all) newer = newer || here < key_of(stream_, fs::path(p).filename().string());
            if (!newer) return handed;  // caught up with the file being written
            last_look = true;
            continue;
        }
        // Finished: anything after the last newline is a line cut short by a crash.
        const std::string was = path_;
        if (!open_after(was)) return handed;
        last_look = false;
    }
    return handed;
}
