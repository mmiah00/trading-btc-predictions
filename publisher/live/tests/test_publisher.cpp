// Tests for the publisher's parts that need no network: build/publisher_tests
#include "forecast.hpp"
#include "market.hpp"
#include "messages.hpp"
#include "tail.hpp"
#include "util.hpp"
#include <pricing_core/pricing.hpp>
#include <simdjson.h>
#include <zstd.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define EQ(a, b) do { ++checks; auto va = (a); auto vb = (b); if (!(va == vb)) { ++failures; \
    std::printf("  FAILED %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)
#define NEAR(a, b, tol) do { ++checks; double va = (a), vb = (b); if (!(std::fabs(va - vb) <= (tol))) { ++failures; \
    std::printf("  FAILED %s:%d: %s = %.6f, expected %.6f\n", __FILE__, __LINE__, #a, va, vb); } } while (0)
static void test(const char* name, const std::function<void()>& f) {
    int before = failures;
    f();
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

// ---- A recorder file, written as the recorder writes it (recorder/src/writer.cpp) ----
class ZFile {
public:
    explicit ZFile(fs::path final_path) : final_(std::move(final_path)), part_(final_.string() + ".part") {
        fs::create_directories(final_.parent_path());
        f_ = std::fopen(part_.c_str(), "wb");
        z_ = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(z_, ZSTD_c_checksumFlag, 1);
    }
    ~ZFile() {
        if (z_) ZSTD_freeCCtx(z_);
        if (f_) std::fclose(f_);
    }
    void line(const std::string& l) { feed(l + "\n", ZSTD_e_continue); }
    void flush() { feed("", ZSTD_e_flush); std::fflush(f_); }   // every 5 s
    void end_frame() { feed("", ZSTD_e_end); std::fflush(f_); }  // every 60 s
    // The compressed bytes of a flush, held back so a test can write half of them.
    std::string flush_bytes() { held_ = true; feed("", ZSTD_e_flush); held_ = false; return std::exchange(hold_, {}); }
    void raw(const std::string& b) { std::fwrite(b.data(), 1, b.size(), f_); std::fflush(f_); }
    void finish() {  // final frame end, then the rename that marks it complete
        feed("", ZSTD_e_end);
        std::fclose(f_);
        f_ = nullptr;
        fs::rename(part_, final_);
    }
    void crash(const fs::path& renamed) { std::fclose(f_); f_ = nullptr; fs::rename(part_, renamed); }

private:
    void feed(const std::string& s, ZSTD_EndDirective mode) {
        ZSTD_inBuffer in{s.data(), s.size(), 0};
        std::vector<char> out(ZSTD_CStreamOutSize());
        for (;;) {
            ZSTD_outBuffer o{out.data(), out.size(), 0};
            size_t rem = ZSTD_compressStream2(z_, &o, &in, mode);
            if (held_) hold_.append(out.data(), o.pos);
            else std::fwrite(out.data(), 1, o.pos, f_);
            if (mode == ZSTD_e_continue ? in.pos == in.size : rem == 0) break;
        }
    }
    fs::path final_;
    std::string part_;
    std::FILE* f_ = nullptr;
    ZSTD_CCtx* z_ = nullptr;
    bool held_ = false;
    std::string hold_;
};

static std::string temp_dir() {
    char dir[] = "/tmp/publisher_test_XXXXXX";
    if (!mkdtemp(dir)) std::abort();
    return dir;
}

// 2026-12-27T20:00:00Z, the hour the sample lines come from.
constexpr int64_t kHour20 = 1798401600000;
static std::string rec(int64_t r_ns, int i) { return "{\"r\":" + std::to_string(r_ns) + ",\"c\":1,\"d\":{\"i\":" + std::to_string(i) + "}}"; }
static int64_t at_s(int s) { return (kHour20 + int64_t(s) * 1000) * 1'000'000; }

struct Collect {
    std::vector<int> got;
    StreamTail::OnLine fn() {
        return [this](int64_t, std::string_view l) {
            auto at = l.find("\"i\":");
            got.push_back(std::atoi(std::string(l.substr(at + 4)).c_str()));
        };
    }
};

static void tail_tests() {
    test("line_recv_ns reads the receive time", [] {
        EQ(line_recv_ns("{\"r\":1798401600083631177,\"c\":1}"), int64_t(1798401600083631177));
        EQ(line_recv_ns("{\"x\":1}"), int64_t(-1));
        EQ(line_recv_ns(""), int64_t(-1));
    });

    test("a growing file is read as far as it has been flushed", [] {
        const std::string dir = temp_dir();
        const fs::path day = fs::path(dir) / "kalshi_index" / "2026-12-27";
        ZFile f(day / "kalshi_index_20261227T200000Z.jsonl.zst");
        StreamTail t(dir, "kalshi_index");
        Collect c;
        t.start_at(kHour20);
        EQ(t.poll(INT64_MAX, c.fn()), size_t(0));  // nothing flushed yet
        for (int i = 0; i < 5; ++i) f.line(rec(at_s(i), i));
        EQ(t.poll(INT64_MAX, c.fn()), size_t(0));  // written but not flushed
        f.flush();
        EQ(t.poll(INT64_MAX, c.fn()), size_t(5));
        EQ(c.got, (std::vector<int>{0, 1, 2, 3, 4}));

        // Half of a flush on disk: nothing yet, and nothing lost.
        for (int i = 5; i < 8; ++i) f.line(rec(at_s(i), i));
        std::string b = f.flush_bytes();
        f.raw(b.substr(0, b.size() / 2));
        t.poll(INT64_MAX, c.fn());
        f.raw(b.substr(b.size() / 2));
        t.poll(INT64_MAX, c.fn());
        EQ(c.got.size(), size_t(8));
        EQ(c.got.back(), 7);

        // A frame ends every minute; the next one is read on.
        f.end_frame();
        for (int i = 8; i < 10; ++i) f.line(rec(at_s(i), i));
        f.flush();
        EQ(t.poll(INT64_MAX, c.fn()), size_t(2));
        EQ(c.got.back(), 9);
        fs::remove_all(dir);
    });

    test("lines wait until their time (replays)", [] {
        const std::string dir = temp_dir();
        ZFile f(fs::path(dir) / "kalshi_index" / "2026-12-27" / "kalshi_index_20261227T200000Z.jsonl.zst");
        for (int i = 0; i < 10; ++i) f.line(rec(at_s(i), i));
        f.finish();
        StreamTail t(dir, "kalshi_index");
        Collect c;
        t.start_at(kHour20);
        EQ(t.poll(at_s(3), c.fn()), size_t(4));  // 0 ... 3, received at or before
        EQ(t.poll(at_s(3), c.fn()), size_t(0));
        EQ(t.poll(at_s(6) - 1, c.fn()), size_t(2));
        EQ(t.poll(INT64_MAX, c.fn()), size_t(4));
        EQ(c.got, (std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
        fs::remove_all(dir);
    });

    test("rotation: the old file is read to its end before the new one", [] {
        const std::string dir = temp_dir();
        const fs::path base = fs::path(dir) / "kalshi_index";
        ZFile a(base / "2026-12-27" / "kalshi_index_20261227T200000Z.jsonl.zst");
        for (int i = 0; i < 3; ++i) a.line(rec(at_s(i), i));
        a.flush();
        StreamTail t(dir, "kalshi_index");
        Collect c;
        t.start_at(kHour20);
        EQ(t.poll(INT64_MAX, c.fn()), size_t(3));
        // Written after that poll, then finished; then the next hour's file, on the next day's folder.
        for (int i = 3; i < 6; ++i) a.line(rec(at_s(i), i));
        a.finish();
        ZFile b(base / "2026-12-28" / "kalshi_index_20261228T000000Z.jsonl.zst");
        for (int i = 6; i < 8; ++i) b.line(rec(at_s(4 * 3600 + i), i));
        b.flush();
        EQ(t.poll(INT64_MAX, c.fn()), size_t(5));
        EQ(c.got, (std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7}));
        CHECK(t.current_file().find("20261228T000000Z") != std::string::npos);
        fs::remove_all(dir);
    });

    test("start_at begins in the file covering the time and skips earlier lines", [] {
        const std::string dir = temp_dir();
        const fs::path day = fs::path(dir) / "kalshi_index" / "2026-12-27";
        ZFile a(day / "kalshi_index_20261227T190000Z.jsonl.zst");
        a.line(rec(at_s(-3600), 100));
        a.finish();
        ZFile b(day / "kalshi_index_20261227T200000Z.jsonl.zst");
        for (int i = 0; i < 20; ++i) b.line(rec(at_s(i), i));
        b.finish();
        StreamTail t(dir, "kalshi_index");
        Collect c;
        t.start_at(kHour20 + 12'000);
        CHECK(t.current_file().find("T200000Z") != std::string::npos);
        t.poll(INT64_MAX, c.fn());
        EQ(c.got.size(), size_t(8));
        EQ(c.got.front(), 12);
        // Before every file: the first one.
        StreamTail early(dir, "kalshi_index");
        early.start_at(kHour20 - 7'200'000);
        CHECK(early.current_file().find("T190000Z") != std::string::npos);
        fs::remove_all(dir);
    });

    test("names taken twice, crashed files and unreadable files", [] {
        const std::string dir = temp_dir();
        const fs::path day = fs::path(dir) / "gemini_bbo" / "2026-12-27";
        ZFile a(day / "gemini_bbo_20261227T200001Z.jsonl.zst");
        a.line(rec(at_s(1), 1));
        a.line(rec(at_s(2), 2));
        a.flush();
        a.line(rec(at_s(3), 3));  // never flushed: lost in the crash
        a.crash(day / "gemini_bbo_20261227T200001Z.crashed.jsonl.zst");
        { std::ofstream(day / "gemini_bbo_20261227T200001Z_1.jsonl.zst") << "this is not zstd data at all\n"; }
        ZFile c2(day / "gemini_bbo_20261227T200001Z_2.jsonl.zst");
        c2.line(rec(at_s(10), 10));
        c2.finish();
        { std::ofstream(day / "gemini_bbo_20261227T200001Z.jsonl.zst.tmp") << "x"; }  // not a data file

        StreamTail t(dir, "gemini_bbo");
        auto files = t.files();
        EQ(files.size(), size_t(3));
        CHECK(files[0].find(".crashed.") != std::string::npos);
        CHECK(files[1].find("_1.jsonl") != std::string::npos);
        CHECK(files[2].find("_2.jsonl") != std::string::npos);
        Collect c;
        t.start_at(kHour20);
        for (int i = 0; i < 4; ++i) t.poll(INT64_MAX, c.fn());
        EQ(c.got, (std::vector<int>{1, 2, 10}));
        fs::remove_all(dir);
    });

    test("a stream with no files yet is found when it starts", [] {
        const std::string dir = temp_dir();
        StreamTail t(dir, "kraken_bbo");
        Collect c;
        t.start_at(kHour20);
        EQ(t.poll(INT64_MAX, c.fn()), size_t(0));
        ZFile a(fs::path(dir) / "kraken_bbo" / "2026-12-27" / "kraken_bbo_20261227T200000Z.jsonl.zst");
        a.line(rec(at_s(1), 1));
        a.flush();
        EQ(t.poll(INT64_MAX, c.fn()), size_t(1));
        fs::remove_all(dir);
    });
}

// ---- The market, from lines the recorder wrote on 2026-12-27 ----
static const std::string kIndex5 =
    R"({"r":1798401600083631177,"c":1798254960875,"d":{"type":"cfbenchmarks_value_5hz","sid":2,"seq":733196,"msg":{"index_id":"BRTI","value_usd":"50159.71000000","source_ts_ms":1798401600000,"received_at":1798401600052,"data":"{\"type\":\"value\",\"time\":1798401600000,\"id\":\"BRTI\",\"value\":\"50159.71\"}"},"sending_ts_ms":1798401600079} })";
static const std::string kIndex1 =
    R"({"r":1798401600085735299,"c":1798254960875,"d":{"type":"cfbenchmarks_value","sid":1,"seq":146640,"msg":{"index_id":"BRTI","received_at":1798401600058,"data":"{\"type\":\"value\",\"time\":1798401600000,\"id\":\"BRTI\",\"value\":\"50159.71\"}","avg_60s_data":{"value":"50173.35983333","window_size":60,"window_start_ts_ms":1798401540000,"window_end_ts_exclusive":1798401600000}},"sending_ts_ms":1798401600081} })";
static const std::string kKraken =
    R"({"r":1798401600151447209,"c":1798254960876,"d":{"channel":"ticker","type":"update","data":[{"symbol":"BTC/USD","bid":50156.3,"bid_qty":0.72307064,"ask":50156.4,"ask_qty":0.28557129,"last":50156.4,"volume":2856.78675232,"vwap":49611.1,"low":48908.4,"high":50355.5,"change":698.8,"change_pct":1.41,"trades":115684,"timestamp":"2026-12-27T20:00:00.096035Z"}]}})";
static const std::string kGemini =
    R"({"r":1798401601105565479,"c":1798254960876,"d":{"u":1794985402825120,"E":1798401601093319671,"s":"btcusd","b":"50156.76000","B":"0.0398753200","a":"50168.00000","A":"3.0000000000","c":"50174.73000","C":"0.0000996400"}})";
static const std::string kBitstamp =
    R"({"r":1798401600033438707,"c":1798333680321,"d":{"data":{"timestamp":"1798401599","microtimestamp":"1798401599972195","bids":[["50163.87","0.70996438"],["50162.02","0.07500000"]],"asks":[["50170.13","0.20000000"],["50171.00","1.00000000"]]},"channel":"order_book_btcusd","event":"data"}})";

static std::string print_line(int64_t time_ms, double value) {
    char v[32];
    std::snprintf(v, sizeof v, "%.2f", value);
    return "{\"r\":" + std::to_string((time_ms + 30) * 1'000'000) +
           R"(,"c":1,"d":{"type":"cfbenchmarks_value","sid":1,"msg":{"index_id":"BRTI","data":"{\"type\":\"value\",\"time\":)" +
           std::to_string(time_ms) + R"(,\"id\":\"BRTI\",\"value\":\")" + v + R"(\"}"}}})";
}

// A Kraken ticker line received at `recv_ms` with its mid at `mid`.
static std::string kraken_line(int64_t recv_ms, double mid) {
    char b[64];
    std::snprintf(b, sizeof b, "\"bid\":%.2f,\"ask\":%.2f", mid - 0.05, mid + 0.05);
    return "{\"r\":" + std::to_string(recv_ms * 1'000'000) + R"(,"c":1,"d":{"channel":"ticker","type":"update","data":[{"symbol":"BTC/USD",)" + b +
           "}]}}";
}

static void market_tests() {
    test("the relayed index is the center while it is fresh", [] {
        Market m;
        const int64_t r = 1798401600083631177;
        CHECK(!m.center(r, 10'000'000'000));
        m.index5(r, kIndex5);
        auto c = m.center(r + 1'000'000'000, 10'000'000'000);
        CHECK(c && *c == 50159.71);
        CHECK(!m.center(r + 10'500'000'000, 10'000'000'000));
        m.index5(r + 1, "{\"r\":1,\"d\":{\"msg\":{\"value_usd\":\"-3\"}}}");  // not a price: ignored
        m.index5(r + 2, "not json");
        CHECK(m.center(r + 1'000'000'000, 10'000'000'000) == 50159.71);
    });

    test("the 1-second index gives the prints, the history and the 24-hour change", [] {
        Market m;
        m.index1(1798401600085735299, kIndex1);
        auto [sum, n] = m.prints(kHour20, kHour20);
        EQ(n, 1);
        EQ(sum, 50159.71);
        // A day of prints, one a second for the first 10 minutes of each hour.
        Market d;
        const int64_t start = kHour20 - 24 * 3'600'000;
        for (int64_t t = start; t <= kHour20 + 30'000; t += 1000)
            if ((t - start) % 3'600'000 < 600'000) d.index1((t + 30) * 1'000'000, print_line(t, 40000 + double(t - start) / 3'600'000));
        auto h = d.history(kHour20 + 30'000);
        EQ(h.front().first, start);
        EQ(h.back().first, kHour20);
        EQ(h.size(), size_t(24 * 2 + 1));  // two 5-minute steps an hour have prints; the last hour has just begun
        NEAR(h.front().second, 40000, 1e-9);
        NEAR(h.back().second, 40024, 1e-9);
        auto ch = d.change24h_pct(kHour20 + 30'000);
        CHECK(ch.has_value());
        NEAR(*ch, (40024 + 30.0 / 3600 - 40000) / 40000 * 100, 1e-3);
        CHECK(!d.change24h_pct(kHour20 + 200'000));  // the newest print is too old by then
        auto [s2, n2] = d.prints(kHour20 + 10'000, kHour20 + 19'000);
        EQ(n2, 10);
        NEAR(s2 / n2, 40024 + 14.5 / 3600, 0.006);  // the prints are to the cent
    });

    test("the exchanges' price is the median of fresh mids", [] {
        Market m;
        CHECK(!m.exchange_price(1798401601105565479));
        m.quote(Venue::Kraken, 1798401600151447209, kKraken);
        m.quote(Venue::Gemini, 1798401601105565479, kGemini);
        m.quote(Venue::Bitstamp, 1798401600033438707, kBitstamp);
        int venues = 0;
        auto p = m.exchange_price(1798401602000000000, &venues);
        EQ(venues, 3);
        CHECK(p.has_value());
        NEAR(*p, (50156.76 + 50168.0) / 2, 1e-9);  // between Kraken's 50156.35 and Bitstamp's 50167.00
        // Over 30 seconds later, with nothing new, none is fresh.
        CHECK(!m.exchange_price(1798401600151447209 + 31'500'000'000));
        // Two venues: the average of the two.
        m.quote(Venue::Kraken, 1798401640000000000, kKraken);
        m.quote(Venue::Gemini, 1798401640000000000, kGemini);
        p = m.exchange_price(1798401641000000000, &venues);
        EQ(venues, 2);
        NEAR(*p, (50156.35 + 50162.38) / 2, 1e-9);
    });

    test("the exchanges' price gives the page's history, 24-hour change and settlement window", [] {
        // A day of Kraken quotes, one a second for the first 10 minutes of each hour.
        Market d;
        const int64_t start = kHour20 - 24 * 3'600'000;
        for (int64_t t = start; t <= kHour20 + 30'000; t += 1000)
            if ((t - start) % 3'600'000 < 600'000) d.quote(Venue::Kraken, (t + 30) * 1'000'000, kraken_line(t + 30, 40000 + double(t - start) / 3'600'000));
        auto h = d.exchange_history(kHour20 + 30'000);
        EQ(h.front().first, start);
        EQ(h.back().first, kHour20);
        EQ(h.size(), size_t(24 * 2 + 1));  // two 5-minute steps an hour have quotes; the last hour has just begun
        NEAR(h.front().second, 40000, 0.01);
        NEAR(h.back().second, 40024, 0.01);
        auto ch = d.exchange_change24h_pct(kHour20 + 30'000);
        CHECK(ch.has_value());
        NEAR(*ch, (40024 + 30.0 / 3600 - 40000) / 40000 * 100, 1e-3);
        CHECK(!d.exchange_change24h_pct(kHour20 + 200'000));  // no quote for over 30 seconds by then
        CHECK(d.history(kHour20 + 30'000).empty());          // the index's views are untouched (the engine's)

        // The settlement window: a sample each second, counted from T-60 s.
        Market w;
        const int64_t settles = kHour20 + 3'600'000;
        for (int64_t t = settles - 70'000; t <= settles - 20'000; t += 1000) {
            w.quote(Venue::Kraken, (t - 500) * 1'000'000, kraken_line(t - 500, 50000 + double(t - settles) / 1000));
            w.sample(t, 10'000'000'000);
        }
        EQ(w.exchange_window(settles - 61'000).second, 0);   // before the window opens
        auto [sum, n] = w.exchange_window(settles - 20'000);
        EQ(n, 41);                                          // T-60 s to T-20 s
        NEAR(sum / n, 50000 - 40, 1e-6);
        w.sample(settles - 5'000, 10'000'000'000);          // the newest quote is 15.5 s old: no sample
        EQ(w.exchange_window(settles - 5'000).second, 41);
        CHECK(!w.window_prints(settles - 20'000).second);   // no index prints: the engine's window is separate
    });

    test("quotes that aren't prices are ignored", [] {
        Market m;
        m.quote(Venue::Kraken, 1, R"({"r":1,"d":{"channel":"heartbeat"}})");
        m.quote(Venue::Kraken, 2, R"({"r":2,"d":{"channel":"status","data":[{"bid":1,"ask":2}]}})");
        m.quote(Venue::Gemini, 3, R"({"r":3,"d":{"s":"btcusd","b":"50170.00","a":"50160.00"}})");  // crossed
        m.quote(Venue::Bitstamp, 4, R"({"r":4,"d":{"data":{},"event":"bts:subscription_succeeded"}})");
        m.quote(Venue::Bitstamp, 5, R"({"r":5,"d":{"data":{"bids":[],"asks":[["1","1"]]}}})");
        CHECK(!m.exchange_price(10));
    });
}

// ---- The forecast ----
static Params params(int64_t made, int64_t close, double tau_s, double variance, double scale, double nu) {
    Params p;
    p.made_ms = made;
    p.close_ms = close;
    p.tau_s = tau_s;
    p.variance = variance;
    p.scale = scale;
    p.nu = nu;
    p.version = "6";
    p.status = "ok";
    const double k = std::sqrt((nu - 2) / nu);
    // Standard normal-ish quantiles are enough here; the shape's own come from R.
    for (int i = 0; i < 50; ++i) {
        const double u = (i + 0.5) / 50;
        p.z.push_back(k * std::sqrt(2.0) * std::erf(2 * u - 1) * 1.6);
    }
    p.z_fan = {-1.4, -0.5, 0.5, 1.4};
    return p;
}

static bool rising(const std::vector<double>& x) {
    for (size_t i = 1; i < x.size(); ++i)
        if (x[i] < x[i - 1]) return false;
    return true;
}

static void forecast_tests() {
    const int64_t close = kHour20 + 3'600'000;  // 21:00
    const int64_t made = kHour20 + 30 * 60'000 + 11'000;  // 20:30:11, as paper trading runs
    const double center = 50159.71, var = 2.118e-5, scale = 1.0089;

    test("at R's moment the width is R's: center x sqrt(variance) x scale", [&] {
        // R's variance covers the whole minutes after its last candle: 29 of them at 20:30:11.
        Params p = params(made, close, 29 * 60, var, scale, 3.45);
        Forecast f = make_forecast(&p, center, kHour20 + 31 * 60'000, {0, 0});
        EQ(f.engine, std::string("ok"));
        EQ(f.version, std::string("6"));
        EQ(f.quantiles.size(), size_t(50));
        CHECK(rising(f.quantiles));
        const double width = center * std::sqrt(var) * scale;
        for (int i : {0, 10, 25, 49}) NEAR(f.quantiles[size_t(i)], center + width * p.z[size_t(i)], 0.006);
        // The fan: each minute to the close, widening, then the settlement itself.
        EQ(f.fan.size(), size_t(29 + 1));
        EQ(f.fan.front().at_ms, f.now_ms);
        EQ(f.fan.front().q05, f.fan.front().q95);
        EQ(f.fan.back().at_ms, close);
        NEAR(f.fan.back().q95, center + width * 1.4, 0.006);
        for (size_t i = 1; i + 1 < f.fan.size(); ++i) CHECK(f.fan[i].q95 - f.fan[i].q05 > f.fan[i - 1].q95 - f.fan[i - 1].q05);
    });

    test("between R's runs it narrows with the time left", [&] {
        Params p = params(made, close, 29 * 60, var, scale, 3.45);
        Forecast a = make_forecast(&p, center, kHour20 + 31 * 60'000, {0, 0});
        Forecast b = make_forecast(&p, center, kHour20 + 35 * 60'000, {0, 0});
        const double wa = a.quantiles[49] - a.quantiles[0], wb = b.quantiles[49] - b.quantiles[0];
        CHECK(wb < wa);
        // Away from the final minute the variance is close to proportional to the time left.
        NEAR(wb / wa, std::sqrt(25.0 / 29.0), 0.01);
    });

    test("in the final minute the prints that count narrow it", [&] {
        const int64_t late_made = kHour20 + 50 * 60'000 + 25'000;  // the last run for this hour, 20:50:25
        Params p = params(late_made, close, 9 * 60, var / 3, scale, 3.45);
        const int64_t now = close - 30'000;  // 20:59:30: prints for 20:59:00 ... 20:59:30 are out
        Forecast none = make_forecast(&p, center, now, {0, 0});
        Forecast some = make_forecast(&p, center, now, {31 * 50000.0, 31});
        EQ(none.engine, std::string("settling"));
        // Averaging: with 30 seconds left only the last 29 prints can still move, each by a share of the average,
        // so the width is far below the index's own over 30 seconds: sqrt(sum of (u/60)^2, u = 1..29) = sqrt(2.38).
        const double one = 1.0, v = p.variance / std::pow(pricing::settlement(1.0, 9 * 60, {&one, 1}).sd, 2);
        const double spread = p.z[49] - p.z[0];
        NEAR(none.quantiles[49] - none.quantiles[0], center * std::sqrt(v * 8555.0 / 3600) * scale * spread, 0.02);
        CHECK(none.quantiles[49] - none.quantiles[0] < 0.3 * center * std::sqrt(v * 30) * scale * spread);
        // The prints so far move only the middle; the ones still to come set the width.
        NEAR(some.quantiles[49] - some.quantiles[0], none.quantiles[49] - none.quantiles[0], 0.02);
        // The middle moves toward the average of the prints so far: (31 x 50000 + 29 x center) / 60.
        const double mid = (some.quantiles[24] + some.quantiles[25]) / 2;
        NEAR(mid, (31 * 50000.0 + 29 * center) / 60, 0.02);
        // More prints than could be out by now: a clock disagreement, so they're left out.
        Forecast wrong = make_forecast(&p, center, now, {45 * 50000.0, 45});
        EQ(wrong.quantiles, none.quantiles);
        // The last second: every print is out, and nothing is left to happen.
        Forecast last = make_forecast(&p, center, close - 1000, {60 * 50000.0, 60});
        NEAR(last.quantiles.front(), 50000, 0.006);
        NEAR(last.quantiles.back(), 50000, 0.006);
        EQ(last.fan.size(), size_t(2));
    });

    test("one hour's forecast carries into the next until R's next run", [&] {
        Params p = params(kHour20 + 50 * 60'000 + 25'000, close, 9 * 60, var / 3, scale, 3.45);
        Forecast f = make_forecast(&p, center, close + 20'000, {0, 0});  // 21:00:20, before R's 21:00:25 run
        EQ(f.engine, std::string("ok"));
        EQ(f.settles_ms, close + 3'600'000);
        CHECK(!f.quantiles.empty());
        EQ(f.fan.back().at_ms, close + 3'600'000);
        CHECK(f.quantiles[49] - f.quantiles[0] > 0);
    });

    test("old, future or missing forecasts turn it off", [&] {
        Params p = params(made, close, 29 * 60, var, scale, 3.45);
        Forecast old = make_forecast(&p, center, made + 11 * 60'000 + 1000, {0, 0});
        EQ(old.engine, std::string("off"));
        CHECK(old.quantiles.empty() && old.fan.empty() && old.version.empty());
        EQ(old.spot, center);
        EQ(make_forecast(&p, center, made - 1000, {0, 0}).engine, std::string("off"));
        EQ(make_forecast(nullptr, center, made, {0, 0}).engine, std::string("off"));
        Params later = params(close + 60'000, close + 3'600'000, 3540, var, scale, 3.45);  // for a later hour
        EQ(make_forecast(&later, center, close - 30 * 60'000, {0, 0}).engine, std::string("off"));
    });

    test("an hour with a release is shown as halted", [&] {
        Params p = params(made, close, 29 * 60, var, scale, 3.45);
        p.status = "release";
        EQ(make_forecast(&p, center, made + 60'000, {0, 0}).engine, std::string("halted"));
        // Carried into the next hour, which has none.
        Params late = params(kHour20 + 50 * 60'000 + 25'000, close, 9 * 60, var / 3, scale, 3.45);
        late.status = "release";
        EQ(make_forecast(&late, center, close + 10'000, {0, 0}).engine, std::string("ok"));
    });

    test("forecast.R's file is read, and a bad one refused", [&] {
        const std::string dir = temp_dir();
        const std::string good = dir + "/forecast.json", bad = dir + "/bad.json";
        std::string z = "[";
        for (int i = 0; i < 50; ++i) z += (i ? "," : "") + std::to_string(-2.5 + i * 0.1);
        z += "]";
        const std::string body = R"({"made":"2026-12-27T15:20:25Z","close":"2026-12-27T16:00:00Z","left":40,"tau":2400,"variance":2.11836952217488e-05,"scale":1.0089017514734,"nu":3.44772727485376,"modelVersion":"6","status":"ok","release":"","z":)" +
                                 z + R"(,"zFan":[-1.44,-0.48,0.48,1.44]})";
        { std::ofstream(good) << body; }
        std::string error;
        auto p = load_params(good, error);
        CHECK(p.has_value());
        if (p) {
            EQ(p->made_ms, parse_iso("2026-12-27T15:20:25Z"));
            EQ(p->close_ms, parse_iso("2026-12-27T16:00:00Z"));
            EQ(p->tau_s, 2400.0);
            NEAR(p->nu, 3.44772727485376, 1e-12);
            EQ(p->version, std::string("6"));
            EQ(p->z.size(), size_t(50));
        }
        std::string falling = body;
        falling.replace(falling.find("[-1.44,-0.48"), 12, "[-0.48,-1.44");
        for (const std::string& b : {std::string("{}"), std::string("not json"), falling,
                                     std::string(body).replace(body.find("\"nu\":3.4"), 8, "\"nu\":1.5")}) {
            { std::ofstream(bad) << b; }
            error.clear();
            CHECK(!load_params(bad, error));
            CHECK(!error.empty());
        }
        CHECK(!load_params(dir + "/missing.json", error));
        fs::remove_all(dir);
    });
}

// ---- Messages ----
static simdjson::dom::element parse(simdjson::dom::parser& p, const std::string& s) {
    simdjson::dom::element e;
    if (p.parse(s).get(e)) {
        std::printf("  not JSON: %s\n", s.substr(0, 200).c_str());
        ++failures;
    }
    return e;
}

static void message_tests() {
    test("a forecast message has the contract's fields", [] {
        Params p = params(kHour20 + 60'000, kHour20 + 3'600'000, 58 * 60, 2e-5, 1, 4);
        Forecast f = make_forecast(&p, 50159.714, kHour20 + 120'000, {0, 0});
        const std::string m = forecast_message(f);
        CHECK(m.find('\n') == std::string::npos);
        simdjson::dom::parser parser;
        auto e = parse(parser, m);
        EQ(std::string_view(e["type"]), std::string_view("forecast"));
        auto d = e["data"];
        EQ(int64_t(d["schemaVersion"]), int64_t(1));
        EQ(std::string_view(d["generatedAt"]), std::string_view("2026-12-27T20:02:00Z"));
        EQ(bool(d["isSample"]), false);
        EQ(std::string_view(d["settlesAt"]), std::string_view("2026-12-27T21:00:00Z"));
        EQ(std::string_view(d["modelVersion"]), std::string_view("6"));
        EQ(std::string_view(d["engineStatus"]), std::string_view("ok"));
        EQ(double(d["spot"]), 50159.71);
        EQ(simdjson::dom::array(d["quantiles"]).size(), size_t(50));
        EQ(simdjson::dom::array(d["fan"]).size(), size_t(59));
        EQ(std::string_view(d["fan"].at(0)["at"]), std::string_view("2026-12-27T20:02:00Z"));
        size_t fields = 0;
        for (auto kv : simdjson::dom::object(d)) (void)kv, ++fields;
        EQ(fields, size_t(9));
    });

    test("an 'off' forecast has no quantiles and no fan", [] {
        Forecast f = make_forecast(nullptr, 50000, kHour20, {0, 0});
        const std::string m = forecast_message(f);
        simdjson::dom::parser parser;
        auto d = parse(parser, m)["data"];
        CHECK(d["quantiles"].is_null());
        EQ(simdjson::dom::array(d["fan"]).size(), size_t(0));
        EQ(std::string_view(d["modelVersion"]), std::string_view("none"));
        EQ(std::string_view(d["engineStatus"]), std::string_view("off"));
        EQ(std::string_view(d["settlesAt"]), std::string_view("2026-12-27T21:00:00Z"));  // on the hour: the next one
    });

    test("tick and history messages", [] {
        simdjson::dom::parser parser;
        auto t = parse(parser, tick_message(kHour20 + 10'000, 50162.375, 1.23456));
        EQ(std::string_view(t["type"]), std::string_view("tick"));
        EQ(std::string_view(t["data"]["at"]), std::string_view("2026-12-27T20:00:10Z"));
        EQ(double(t["data"]["price"]), 50162.38);
        EQ(double(t["data"]["change24hPct"]), 1.23);
        simdjson::dom::parser p2;
        CHECK(parse(p2, tick_message(kHour20, 50000, std::nullopt))["data"]["change24hPct"].is_null());
        simdjson::dom::parser p3;
        auto h = parse(p3, history_message(kHour20, {{kHour20 - 300'000, 50000.004}, {kHour20, 50100.5}}));
        EQ(std::string_view(h["type"]), std::string_view("history"));
        auto pts = simdjson::dom::array(h["data"]["points"]);
        EQ(pts.size(), size_t(2));
        EQ(std::string_view(pts.at(0).at(0)), std::string_view("2026-12-27T19:55:00Z"));
        EQ(double(pts.at(0).at(1)), 50000.0);
        EQ(bool(h["data"]["isSample"]), false);
    });

    test("signals.json is passed on as one line, and only if it is a JSON object", [] {
        auto m = signals_message("{\n  \"schemaVersion\": 1,\n  \"signals\": []\n}\n");
        CHECK(m.has_value());
        if (m) EQ(*m, std::string(R"({"type":"signals","data":{"schemaVersion":1,"signals":[]}})"));
        CHECK(!signals_message("[1,2]"));
        CHECK(!signals_message("{\"a\":"));
        CHECK(!signals_message(""));
    });

    test("times and cents", [] {
        EQ(iso(kHour20), std::string("2026-12-27T20:00:00Z"));
        EQ(iso(kHour20 + 999), std::string("2026-12-27T20:00:00Z"));
        EQ(parse_iso("2026-12-27T20:00:00Z"), kHour20);
        EQ(parse_iso("2026-12-27 20:00:00"), int64_t(-1));
        EQ(parse_iso("2026-12-27T20:00:00Zjunk"), int64_t(-1));
        EQ(cents(50159.714), std::string("50159.71"));
        EQ(cents(50159.715001), std::string("50159.72"));
        EQ(next_settlement(kHour20), kHour20 + 3'600'000);
        EQ(next_settlement(kHour20 - 1), kHour20);
    });
}

int main() {
    tail_tests();
    market_tests();
    forecast_tests();
    message_tests();
    std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
