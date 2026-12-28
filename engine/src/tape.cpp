#include "tape.hpp"
#include <zstd.h>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
constexpr int64_t kSec = 1'000'000'000;
constexpr int64_t kHourNs = 3600 * kSec;

// A number with at most `decimals` places, trailing zeros dropped; null if it isn't finite.
std::string num(double x, int decimals) {
    if (!std::isfinite(x)) return "null";
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", decimals, x);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}

std::string text(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out + "\"";
}

std::string utc_format(int64_t ns, const char* fmt) {
    std::time_t s = std::time_t(ns / kSec);
    std::tm t{};
    gmtime_r(&s, &t);
    char b[64];
    std::strftime(b, sizeof b, fmt, &t);
    return b;
}
}  // namespace

std::string tape_line(const Snapshot& s, int64_t written_ns) {
    std::string o;
    o.reserve(4096);
    o += "{\"r\":" + std::to_string(written_ns) + ",\"c\":0,\"d\":{\"type\":\"tape\"";
    o += ",\"t\":" + std::to_string(s.at_ms) + ",\"settles\":" + std::to_string(s.settles_ms);
    o += ",\"tau\":" + num(double(s.settles_ms - s.at_ms) / 1000, 3);
    o += ",\"event\":" + (s.event.empty() ? std::string("null") : text(s.event));
    o += ",\"status\":" + text(s.status) + ",\"why\":" + text(s.why);
    o += ",\"center\":" + (s.center ? num(*s.center, 2) : std::string("null"));
    o += ",\"center_age_ms\":" + std::to_string(s.center_age_ms);
    o += ",\"prints\":" + std::to_string(s.prints.second) + ",\"prints_sum\":" + num(s.prints.first, 2);
    if (s.params) {
        const Params& p = *s.params;
        o += ",\"model\":{\"version\":" + text(p.version) + ",\"made\":" + std::to_string(p.made_ms) + ",\"tau\":" + num(p.tau_s, 3);
        char v[32];
        std::snprintf(v, sizeof v, "%.6g", p.variance);
        o += std::string(",\"variance\":") + v + ",\"scale\":" + num(p.scale, 4) + ",\"nu\":" + num(p.nu, 3);
        o += std::string(",\"release\":") + (p.status == "release" ? "true" : "false") + "}";
    } else {
        o += ",\"model\":null";
    }
    if (s.dist) o += ",\"mean\":" + num(s.dist->mean, 2) + ",\"sd\":" + num(s.dist->sd, 2) + ",\"width\":" + num(s.dist->width, 2);
    else o += ",\"mean\":null,\"sd\":null,\"width\":null";
    o += ",\"books\":{\"trusted\":" + std::to_string(s.books_trusted) + ",\"markets\":" + std::to_string(s.strikes.size()) +
         ",\"age_ms\":" + std::to_string(s.book_age_ms) + "}";
    o += ",\"strikes\":[";
    bool first = true;
    for (const StrikeValue& v : s.strikes) {
        if (!worth_logging(v)) continue;
        if (!first) o += ',';
        first = false;
        o += "{\"strike\":" + num(v.market->strike, 2) + ",\"p1\":" + num(v.p1, 6);
        if (!v.quote) {
            o += ",\"book\":false}";
            continue;
        }
        if (v.quote->bid_e4 >= 0) o += ",\"bid\":" + num(v.quote->bid_e4 / 1e4, 4) + ",\"bid_size\":" + num(v.quote->bid_size_e2 / 100.0, 2);
        if (v.quote->ask_e4 >= 0) o += ",\"ask\":" + num(v.quote->ask_e4 / 1e4, 4) + ",\"ask_size\":" + num(v.quote->ask_size_e2 / 100.0, 2);
        o += '}';
    }
    o += "]}}";
    return o;
}

TapeWriter::TapeWriter(std::string dir) : dir_(std::move(dir)), out_(ZSTD_CStreamOutSize()) {
    const fs::path root = fs::path(dir_) / "engine_tape";
    fs::create_directories(root);
    std::vector<fs::path> stale;
    for (auto& e : fs::recursive_directory_iterator(root))
        if (e.is_regular_file() && e.path().extension() == ".part") stale.push_back(e.path());
    for (auto& p : stale) {
        std::string s = p.string();
        s = s.substr(0, s.size() - std::string(".jsonl.zst.part").size()) + ".crashed.jsonl.zst";
        fs::rename(p, s);
    }
}

TapeWriter::~TapeWriter() {
    try {
        finish();
    } catch (...) {
    }
    if (z_) ZSTD_freeCCtx(z_);
}

void TapeWriter::open(int64_t now_ns) {
    hour_ = now_ns / kHourNs;
    const fs::path d = fs::path(dir_) / "engine_tape" / utc_format(now_ns, "%Y-%m-%d");
    fs::create_directories(d);
    const std::string base = "engine_tape_" + utc_format(now_ns, "%Y%m%dT%H%M%SZ");
    fs::path final_path = d / (base + ".jsonl.zst");
    for (int i = 1; fs::exists(final_path) || fs::exists(final_path.string() + ".part"); ++i)
        final_path = d / (base + "_" + std::to_string(i) + ".jsonl.zst");
    final_ = final_path.string();
    part_ = final_ + ".part";
    f_ = std::fopen(part_.c_str(), "wb");
    if (!f_) throw std::runtime_error("cannot open " + part_);
    if (!z_) z_ = ZSTD_createCCtx();
    ZSTD_CCtx_reset(z_, ZSTD_reset_session_only);
    ZSTD_CCtx_setParameter(z_, ZSTD_c_compressionLevel, 3);
    ZSTD_CCtx_setParameter(z_, ZSTD_c_checksumFlag, 1);
    last_flush_ns_ = last_frame_ns_ = now_ns;
    dirty_ = in_frame_ = false;
}

void TapeWriter::feed(const char* p, size_t n, int mode) {
    ZSTD_inBuffer in{p, n, 0};
    for (;;) {
        ZSTD_outBuffer o{out_.data(), out_.size(), 0};
        const size_t rem = ZSTD_compressStream2(z_, &o, &in, ZSTD_EndDirective(mode));
        if (ZSTD_isError(rem)) throw std::runtime_error(std::string("zstd: ") + ZSTD_getErrorName(rem));
        if (o.pos && std::fwrite(out_.data(), 1, o.pos, f_) != o.pos) throw std::runtime_error("write failed (disk full?): " + part_);
        if (mode == ZSTD_e_continue ? in.pos == in.size : rem == 0) break;
    }
    if (n) dirty_ = in_frame_ = true;
}

void TapeWriter::write(int64_t now_ns, const std::string& line) {
    if (f_ && now_ns / kHourNs != hour_) finish();
    if (!f_) open(now_ns);
    feed(line.data(), line.size(), ZSTD_e_continue);
    feed("\n", 1, ZSTD_e_continue);
    ++lines_;
}

void TapeWriter::tick(int64_t now_ns) {
    if (!f_) return;
    if (in_frame_ && now_ns - last_frame_ns_ > 60 * kSec) {
        feed(nullptr, 0, ZSTD_e_end);
        if (std::fflush(f_) != 0) throw std::runtime_error("flush failed (disk full?): " + part_);
        in_frame_ = dirty_ = false;
        last_frame_ns_ = last_flush_ns_ = now_ns;
    } else if (dirty_ && now_ns - last_flush_ns_ > 5 * kSec) {
        feed(nullptr, 0, ZSTD_e_flush);
        if (std::fflush(f_) != 0) throw std::runtime_error("flush failed (disk full?): " + part_);
        dirty_ = false;
        last_flush_ns_ = now_ns;
    }
}

void TapeWriter::finish() {
    if (!f_) return;
    if (in_frame_) feed(nullptr, 0, ZSTD_e_end);
    std::fflush(f_);
    fsync(fileno(f_));
    const int rc = std::fclose(f_);
    f_ = nullptr;
    in_frame_ = dirty_ = false;
    if (rc != 0) throw std::runtime_error("close failed: " + part_);
    fs::rename(part_, final_);
}
