// The maker rules' shadow quoting (shadow.hpp) over recorded hours: E9-M's rule, and with --out-favorite E10-M's too,
// decides every 0.2 seconds of an hour from what had been received by then, and the trades that followed say which
// hypothetical orders would have filled. E10-M keeps off the markets E9-M holds under the same fill model, as it would
// live (Decision 94). It holds no key and sends no orders. Results go to CSV files for research/maker/shadow_report.R.
//
//   kalshi_shadow --catch-up            every settled hour not yet in the output, from --first, at most 6 days back
//                                       (the recorder keeps a week of files on the server); the server runs this
//                                       hourly
//   kalshi_shadow --settles 2026-12-28T21:00:00Z --hours 3
//                                       the hours settling at those times
// Options: --data DIR          the recorder's files (default ~/recorder/data/raw)
//          --params-log FILE   publisher/forecast.R's log (default ~/paper/data/publisher/forecast_log.csv)
//          --out DIR           E9-M's orders.csv, trades.csv and events.csv are added to here
//                              (default ~/engine/data/shadow_maker)
//          --out-favorite DIR  E10-M's, likewise (none without it); --catch-up does each hour either output lacks, and
//                              adds it only to those
//          --first TIME        the earliest hour for --catch-up (default 2026-12-28T20:00:00Z, the forecast log's first)
//          --latency S         L, the cancel latency: in the margin, and how long an order takes to go live and to be
//                              canceled (default 1, a placeholder until Decision 85's measurement)
//          --tick S            time between decisions (default 0.2)
#include "feeds.hpp"
#include "params_log.hpp"
#include "pricer.hpp"
#include "shadow.hpp"
#include "util.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace {
constexpr int64_t kHourMs = 3'600'000;

struct Options {
    std::string data, params_log, out, out_favorite;
    int64_t settles_ms = -1, first_ms = -1;
    int hours = 1;
    bool catch_up = false;
    ShadowSettings set, favorite;   // E9-M's and E10-M's
};

Options parse(int argc, char** argv) {
    Options o;
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".";
    o.data = home + "/recorder/data/raw";
    o.params_log = home + "/paper/data/publisher/forecast_log.csv";
    o.out = home + "/engine/data/shadow_maker";
    o.first_ms = parse_iso("2026-12-28T20:00:00Z");
    auto hour = [](const std::string& a, const std::string& v) {
        const int64_t t = parse_iso(v);
        if (t < 0 || t % kHourMs) throw std::invalid_argument(a + " needs a whole hour like 2026-12-28T21:00:00Z");
        return t;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
            return argv[++i];
        };
        if (a == "--data") o.data = value();
        else if (a == "--params-log") o.params_log = value();
        else if (a == "--out") o.out = value();
        else if (a == "--out-favorite") o.out_favorite = value();
        else if (a == "--catch-up") o.catch_up = true;
        else if (a == "--settles") o.settles_ms = hour(a, value());
        else if (a == "--first") o.first_ms = hour(a, value());
        else if (a == "--hours") o.hours = std::stoi(value());
        else if (a == "--latency") o.set.rule.latency_s = std::stod(value());
        else if (a == "--tick") o.set.tick_s = std::stod(value());
        else throw std::invalid_argument("unknown option " + a);
    }
    if (o.catch_up == (o.settles_ms >= 0)) throw std::invalid_argument("give either --catch-up or --settles");
    if (o.hours < 1 || !(o.set.tick_s >= 0.05 && o.set.tick_s <= 5) || !(o.set.rule.latency_s >= 0 && o.set.rule.latency_s <= 30))
        throw std::invalid_argument("--hours, --tick or --latency is out of range");
    if (!o.out_favorite.empty() && fs::weakly_canonical(o.out_favorite) == fs::weakly_canonical(o.out))
        throw std::invalid_argument("--out-favorite must be another directory than --out");
    o.favorite = o.set;
    o.favorite.rule = e10m_rule();
    o.favorite.rule.latency_s = o.set.rule.latency_s;
    o.favorite.more_columns = true;
    return o;
}

// The hours already in events.csv, by settlement time.
std::set<int64_t> done_hours(const fs::path& events) {
    std::set<int64_t> done;
    std::ifstream in(events);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        std::stringstream ss(line);
        std::string model, event, settles;
        if (std::getline(ss, model, ',') && std::getline(ss, event, ',') && std::getline(ss, settles, ','))
            try { done.insert(std::stoll(settles)); } catch (...) {}
    }
    return done;
}

void append(const fs::path& file, const char* header, const std::string& rows) {
    const bool fresh = !fs::exists(file) || fs::file_size(file) == 0;
    if (!fresh) {
        // Rows with other columns would spoil the file.
        std::ifstream in(file);
        std::string first;
        std::getline(in, first);
        if (first + "\n" != header) throw std::runtime_error(file.string() + " has other columns than these rows; move it aside");
    }
    std::ofstream out(file, std::ios::app);
    if (fresh) out << header;
    out << rows;
    if (!out.flush()) throw std::runtime_error("cannot write " + file.string());
}

std::string describe(const ShadowQuoter& q) {
    const EventSummary& e = q.summary();
    std::string s = std::string(model_name(q.model())) + " " + std::to_string(e.quotes) + " quotes, ";
    return s + (e.fill_ms >= 0 ? "filled at " + iso(e.fill_ms).substr(11) : std::string("no fill"));
}

void write_out(const std::string& out, const ShadowSettings& set, std::vector<ShadowQuoter>& q, const std::map<std::string, bool>& results) {
    std::string orders, seen, events;
    for (auto& x : q) {
        x.finish(results);
        orders += order_rows(x);
        seen += trade_rows(x);
        events += event_row(x);
    }
    fs::create_directories(out);
    const fs::path dir(out);
    append(dir / "orders.csv", orders_header(set), orders);
    append(dir / "trades.csv", kTradesHeader, seen);
    append(dir / "events.csv", events_header(set), events);  // last: it marks the hour done
}

// One hour: decisions from 60 minutes before settlement to the settlement, then Kalshi's results. E9-M's quoters run
// even when only E10-M's output needs the hour, since E10-M keeps off E9-M's markets.
void run_hour(const Options& o, const ParamsLog& log, int64_t settles, bool e9m_out, bool e10m_out) {
    const int64_t from = settles - kHourMs;
    RecorderFeeds feeds(o.data);
    feeds.start(from);
    StreamTail trades(o.data, "kalshi_trade");
    trades.start_at(from);
    std::vector<ShadowQuoter> q{{FillModel::generous, o.set, settles}, {FillModel::strict, o.set, settles}};
    std::vector<ShadowQuoter> f;
    if (e10m_out) f = {{FillModel::generous, o.favorite, settles}, {FillModel::strict, o.favorite, settles}};
    const int64_t step = std::max<int64_t>(1, int64_t(o.set.tick_s * 1000));
    for (int64_t t = from; t < settles; t += step) {
        feeds.catch_up(t);
        trades.poll(t * 1'000'000, [&](int64_t, std::string_view l) {
            if (auto tr = parse_trade(l)) {
                for (auto& x : q) x.trade(*tr);
                for (auto& x : f) x.trade(*tr);
            }
        });
        const Snapshot s = price(t, feeds.market(), feeds.books(), log.at(t));
        for (auto& x : q) x.tick(s);
        for (size_t k = 0; k < f.size(); ++k) {
            const std::set<std::string> held = q[k].held();   // the same fill model's E9-M
            f[k].tick(s, &held);
        }
    }
    std::map<std::string, bool> results;
    StreamTail life(o.data, "kalshi_lifecycle");
    life.start_at(settles);
    life.poll((settles + 15 * 60'000) * 1'000'000, [&](int64_t, std::string_view l) {
        if (auto r = parse_result(l)) results[r->first] = r->second;
    });
    if (e9m_out) write_out(o.out, o.set, q, results);
    if (e10m_out) write_out(o.out_favorite, o.favorite, f, results);
    const std::string name = q[0].summary().event.empty() ? "no event" : q[0].summary().event;
    std::string line = iso(settles) + " " + name + ": ";
    if (e9m_out) line += "E9-M " + describe(q[0]) + "; " + describe(q[1]);
    if (e10m_out) line += std::string(e9m_out ? "; " : "") + "E10-M " + describe(f[0]) + "; " + describe(f[1]);
    log_line(line + (results.empty() ? "; no results from Kalshi yet" : ""));
}
}  // namespace

int main(int argc, char** argv) {
    Options o;
    try {
        o = parse(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\nusage: kalshi_shadow (--catch-up [--first TIME] | --settles TIME [--hours N]) [--data DIR] "
                     "[--params-log FILE] [--out DIR] [--out-favorite DIR] [--latency S] [--tick S]\n";
        return 2;
    }
    try {
        ParamsLog log;
        std::string error;
        if (!log.load(o.params_log, error)) throw std::runtime_error(error);
        struct Hour { int64_t settles; bool e9m, e10m; };
        std::vector<Hour> hours;
        const bool favorite = !o.out_favorite.empty();
        if (o.catch_up) {
            // Settled at least 5 minutes ago, so Kalshi's results (about 80 s after) are in the recorder's files.
            const int64_t now = wall_ms(), last = (now - 5 * 60'000) / kHourMs * kHourMs;
            const int64_t first = std::max(o.first_ms, (now - 6 * 24 * kHourMs) / kHourMs * kHourMs);
            const auto done = done_hours(fs::path(o.out) / "events.csv");
            const auto done_f = favorite ? done_hours(fs::path(o.out_favorite) / "events.csv") : std::set<int64_t>{};
            for (int64_t h = first; h <= last; h += kHourMs) {
                const Hour x{h, !done.count(h), favorite && !done_f.count(h)};
                if (x.e9m || x.e10m) hours.push_back(x);
            }
        } else {
            for (int i = 0; i < o.hours; ++i) hours.push_back({o.settles_ms + i * kHourMs, true, favorite});
        }
        for (const Hour& h : hours) run_hour(o, log, h.settles, h.e9m, h.e10m);
        if (hours.empty()) log_line("nothing new to do");
        return 0;
    } catch (const std::exception& e) {
        log_line(std::string("stopping: ") + e.what());
        return 1;
    }
}
