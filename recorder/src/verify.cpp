// Checks recorded data: rebuilds Kalshi books and compares them with REST snapshots,
// and reports gaps, disconnects, silences, and data volume.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <simdjson.h>
#include <string>
#include <vector>
#include <zstd.h>

namespace fs = std::filesystem;
namespace od = simdjson::ondemand;

// Fixed-point string to integer, 4 decimal places. No floats involved.
static int64_t fixed4(std::string_view s) {
    bool neg = !s.empty() && s[0] == '-';
    if (neg) s.remove_prefix(1);
    int64_t v = 0;
    int dec = -1;
    for (char c : s) {
        if (c == '.') { dec = 0; continue; }
        if (dec == 4) break;
        v = v * 10 + (c - '0');
        if (dec >= 0) ++dec;
    }
    for (int d = std::max(dec, 0); d < 4; ++d) v *= 10;
    return neg ? -v : v;
}

static void read_lines(const fs::path& p, const std::function<void(std::string&)>& fn) {
    std::unique_ptr<FILE, int (*)(FILE*)> f(std::fopen(p.c_str(), "rb"), std::fclose);
    if (!f) { std::printf("cannot open %s\n", p.c_str()); return; }
    std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> z(ZSTD_createDCtx(), ZSTD_freeDCtx);
    std::vector<char> in(ZSTD_DStreamInSize()), out(ZSTD_DStreamOutSize());
    std::string line;
    while (size_t n = std::fread(in.data(), 1, in.size(), f.get())) {
        ZSTD_inBuffer ib{in.data(), n, 0};
        for (;;) {
            ZSTD_outBuffer ob{out.data(), out.size(), 0};
            size_t r = ZSTD_decompressStream(z.get(), &ob, &ib);
            if (ZSTD_isError(r)) { std::printf("  damaged data in %s: %s\n", p.c_str(), ZSTD_getErrorName(r)); return; }
            for (size_t i = 0; i < ob.pos; ++i) {
                if (out[i] != '\n') { line += out[i]; continue; }
                line.reserve(line.size() + simdjson::SIMDJSON_PADDING);
                fn(line);
                line.clear();
            }
            if (ib.pos == ib.size && ob.pos < ob.size) break;
        }
    }
}

using Side = std::map<int64_t, int64_t>;  // price -> size
struct Book { Side yes, no; bool operator==(const Book&) const = default; };

static Side side_of(simdjson::simdjson_result<od::value> levels) {
    Side s;
    od::array a;
    if (levels.get(a)) return s;
    for (auto lv : a) {
        std::vector<std::string_view> v;
        for (auto x : lv) v.push_back(std::string_view(x));
        if (v.size() == 2 && fixed4(v[1]) != 0) s[fixed4(v[0])] = fixed4(v[1]);
    }
    return s;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--cat") {
        read_lines(argv[2], [](std::string& l) { std::puts(l.c_str()); });
        return 0;
    }
    if (argc != 2) { std::fprintf(stderr, "usage: verify DATA_DIR | verify --cat FILE\n"); return 2; }
    std::map<std::string, std::vector<fs::path>> files;
    for (auto& e : fs::recursive_directory_iterator(argv[1])) {
        std::string name = e.path().filename().string();
        if (e.is_regular_file() && (name.ends_with(".zst") || name.ends_with(".zst.part"))) files[name.substr(0, name.rfind('_', name.find("T")))].push_back(e.path());
    }
    for (auto& [_, v] : files)
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.filename() < b.filename(); });

    // REST checks, by ticker. Each passes if the rebuilt book equals the REST book at
    // some moment around the request, because REST and WebSocket timing differ.
    struct Check { int64_t from, to; Book rest; bool ok = false, seen = false; };
    std::map<std::string, std::vector<Check>> checks;
    od::parser parser;
    auto stream = [&](const char* s, auto fn) {
        for (auto& p : files[s])
            read_lines(p, [&](std::string& l) {
                try {
                    auto doc = parser.iterate(l.data(), l.size(), l.capacity());
                    int64_t r = doc["r"];
                    uint64_t c = doc["c"];
                    fn(r, c, doc["d"]);
                } catch (const simdjson::simdjson_error& e) {
                    std::printf("  bad line in %s: %s\n", p.c_str(), e.what());
                }
            });
    };
    constexpr int64_t kSec = 1'000'000'000;
    stream("kalshi_rest_book", [&](int64_t r, uint64_t, auto d) {
        std::string t{std::string_view(d["ticker"])};
        int64_t sent = d["sent_ns"];
        Book b;
        auto o = d["book"]["orderbook_fp"];
        b.yes = side_of(o["yes_dollars"]);
        b.no = side_of(o["no_dollars"]);
        checks[t].push_back({sent - 3 * kSec, r + 2 * kSec, std::move(b)});
    });

    std::map<std::string, Book> books;
    std::map<std::string, uint64_t> book_conn;
    std::map<std::string, int64_t> since;  // when the current book state began
    std::map<std::string, int64_t> clock, snap_clock;  // exchange clock of the last change and last snapshot
    uint64_t negative = 0, orphan = 0, resnap = 0, resnap_diff = 0, resnap_newer = 0, stale = 0;
    auto test = [&](const std::string& t, int64_t until) {
        auto it = checks.find(t);
        if (it == checks.end() || !since.count(t)) return;
        for (auto& c : it->second)
            if (since[t] <= c.to && until >= c.from) { c.seen = true; if (!c.ok) c.ok = books[t] == c.rest; }
    };
    int64_t last = 0;
    stream("kalshi_book", [&](int64_t r, uint64_t c, auto d) {
        last = r;
        std::string type{std::string_view(d["type"])};
        auto m = d["msg"];
        std::string t{std::string_view(m["market_ticker"])};
        int64_t clk = m["clock"];
        test(t, r);
        if (type == "orderbook_snapshot") {
            Book b;
            b.yes = side_of(m["yes_dollars_fp"]);
            b.no = side_of(m["no_dollars_fp"]);
            if (book_conn.count(t) && book_conn[t] == c) {
                ++resnap;
                // A snapshot can carry changes newer than the last one sent separately.
                // With an equal clock, the two books must be identical.
                if (!(books[t] == b) && !(b.yes.empty() && b.no.empty())) ++(clk > clock[t] ? resnap_newer : resnap_diff);
            }
            books[t] = std::move(b);
            book_conn[t] = c;
            snap_clock[t] = clk;
            clock[t] = clk;
        } else {
            int64_t px = fixed4(std::string_view(m["price_dollars"])), dq = fixed4(std::string_view(m["delta_fp"]));
            std::string_view s = m["side"];
            if (!book_conn.count(t) || book_conn[t] != c) { ++orphan; return; }
            if (clk <= snap_clock[t]) { ++stale; return; }  // already in the snapshot; changes may share a clock
            clock[t] = clk;
            auto& side = s == "yes" ? books[t].yes : books[t].no;
            int64_t q = side[px] += dq;
            if (q < 0) ++negative;
            if (q <= 0) side.erase(px);
        }
        since[t] = r;
    });
    for (auto& [t, _] : books) test(t, last);

    size_t total = 0, ok = 0, unseen = 0;
    for (auto& [t, v] : checks)
        for (auto& c : v) {
            if (!c.seen || c.to > last + 5 * kSec) { ++unseen; continue; }
            ++total;
            ok += c.ok;
            if (!c.ok) std::printf("  mismatch: %s\n", t.c_str());
        }
    std::printf("Books rebuilt: %zu markets\n", books.size());
    std::printf("REST checks matched: %zu of %zu (%zu could not be compared)\n", ok, total, unseen);
    std::printf("Repeat snapshots that disagreed with the rebuilt book: %llu of %llu\n", (unsigned long long)resnap_diff, (unsigned long long)resnap);
    std::printf("  (%llu more carried newer changes, which is expected; %llu changes were already in a snapshot)\n", (unsigned long long)resnap_newer, (unsigned long long)stale);
    std::printf("Negative sizes: %llu, changes without a starting snapshot: %llu\n", (unsigned long long)negative, (unsigned long long)orphan);

    std::map<std::string, int> kinds;
    std::vector<double> rtt;
    stream("recorder_events", [&](int64_t, uint64_t, auto d) {
        std::string k{std::string_view(d["kind"])};
        std::string f{std::string_view(d["feed"])};
        if (k == "rest_rtt_ns") rtt.push_back(double(int64_t(d["detail"])) / 1e6);
        if (k == "gap" || k == "disconnect" || k == "connect" || k == "dropped" || k == "error" || k == "bad_message" || k == "rest_error")
            ++kinds[k + " " + f];
    });
    std::printf("\nEvents:\n");
    for (auto& [k, n] : kinds) std::printf("  %-32s %d\n", k.c_str(), n);
    if (!rtt.empty()) {
        std::sort(rtt.begin(), rtt.end());
        std::printf("Kalshi REST round trip: median %.1f ms, 95th percentile %.1f ms\n", rtt[rtt.size() / 2], rtt[rtt.size() * 95 / 100]);
    }

    std::printf("\n%-22s %10s %10s %12s %12s\n", "stream", "messages", "MB", "MB/day", "longest quiet");
    double day = 0;
    for (auto& [s, v] : files) {
        uint64_t n = 0;
        int64_t first = 0, prev = 0, quiet = 0;
        double mb = 0;
        for (auto& p : v) mb += double(fs::file_size(p)) / 1e6;
        stream(s.c_str(), [&](int64_t r, uint64_t, auto) {
            if (!first) first = r;
            if (prev) quiet = std::max(quiet, r - prev);
            prev = r;
            ++n;
        });
        double hours = std::max(double(prev - first) / 3.6e12, 1e-9), rate = n > 1 ? mb / hours * 24 : 0;
        day += rate;
        std::printf("%-22s %10llu %10.2f %12.1f %11.1fs\n", s.c_str(), (unsigned long long)n, mb, rate, double(quiet) / 1e9);
    }
    std::printf("Total: about %.0f MB per day (short runs overstate this)\n", day);
    return ok == total && !negative && !orphan && !resnap_diff ? 0 : 1;
}
