// The engine's live loop, first part (plan Decision 84): each second it prices every strike of the event settling next
// from the model's forecast and the relayed index, and writes the model tape (Decision 21, tape.hpp). It holds no key
// and sends no orders.
//
// For now it reads the recorder's files, as the dashboard publisher does. The recorder flushes them every 5 seconds,
// so live inputs can be up to about 5 seconds late; the tape records each input's age. Live quoting (E9-M) needs the
// engine's own WebSocket, which comes with the private feeds. Replays of recorded files are exact: each second sees
// only what had been received by then.
//
//   kalshi_engine                              live: writes ~/engine/data/engine_tape/<date>/...
//   kalshi_engine --replay 2026-12-28T21:00:00Z --seconds 3600 --params-log forecast_log.csv --print
//                                              a recorded hour, as fast as it can, one tape line per second on stdout
// Options: --data DIR        the recorder's files (default ~/recorder/data/raw)
//          --params FILE     publisher/forecast.R's forecast.json, reread when it changes
//                            (default ~/paper/data/publisher/forecast.json)
//          --params-log FILE publisher/forecast.R's forecast_log.csv: each moment gets the forecast current then
//          --tape DIR        where the tape goes (default ~/engine/data); --print writes it to stdout instead
#include "kalshi_book.hpp"
#include "params_log.hpp"
#include "pricer.hpp"
#include "tail.hpp"
#include "tape.hpp"
#include "util.hpp"
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace {
std::atomic<bool> stopping{false};

struct Options {
    std::string data, params, params_log, tape;
    int64_t replay_ms = -1, seconds = -1;
    bool print = false;
};

std::optional<fs::file_time_type> mtime(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    return t;
}

class Engine {
public:
    explicit Engine(const Options& o)
        : o_(o), i5_(o.data, "kalshi_index_5hz"), i1_(o.data, "kalshi_index"), book_(o.data, "kalshi_book"),
          list_(o.data, "kalshi_market_list"), events_(o.data, "recorder_events") {
        if (!o.params_log.empty()) {
            std::string error;
            if (!log_.load(o.params_log, error)) throw std::runtime_error(error);
            use_log_ = true;
        }
    }

    // Reads enough of the recorder's files to know the state at `now_ms`: the index of the last two minutes, the
    // market list of the last 30 (a full one is saved at least every 10), and the books since the top of the hour,
    // when Kalshi sends fresh snapshots of every book.
    void start(int64_t now_ms) {
        const int64_t hour = now_ms - now_ms % 3'600'000;
        i5_.start_at(now_ms - 120'000);
        i1_.start_at(now_ms - 120'000);
        list_.start_at(now_ms - 30 * 60'000);
        book_.start_at(hour);
        events_.start_at(hour);
        catch_up(now_ms);
    }

    // Everything received at or before `now_ms`. The recorder's reports of lost book messages are applied in time
    // order with the book messages, so the snapshots it asks for afterwards restore trust.
    void catch_up(int64_t now_ms) {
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

    Snapshot step(int64_t now_ms) {
        const Params* p = nullptr;
        if (use_log_) p = log_.at(now_ms);
        else p = live_params();
        return price(now_ms, market_, books_, p);
    }

    static std::string summary(const Snapshot& s) {
        std::ostringstream o;
        o << (s.event.empty() ? "no event" : s.event) << ": " << s.status;
        if (!s.why.empty()) o << " (" << s.why << ")";
        int taped = 0;
        for (auto& v : s.strikes) taped += worth_logging(v);
        o << "; " << taped << " of " << s.strikes.size() << " strikes on the tape, " << s.books_trusted << " books trusted";
        o << "; index " << (s.center_age_ms < 0 ? std::string("missing") : std::to_string(s.center_age_ms / 1000) + " s old");
        o << "; books " << (s.book_age_ms < 0 ? std::string("missing") : std::to_string(s.book_age_ms / 1000) + " s old");
        if (s.params) o << "; forecast v" << s.params->version << " made " << (s.at_ms - s.params->made_ms) / 1000 << " s ago";
        if (s.dist) o << ", width $" << cents(s.dist->width);
        return o.str();
    }

    std::string book_health() const {
        return std::to_string(books_.gaps()) + " losses of book messages or inconsistent changes; " + std::to_string(books_.jumps()) +
               " jumps in sequence numbers (Kalshi's acknowledgments are left out of the recorder's book files)";
    }

private:
    const Params* live_params() {
        const fs::path pf = o_.params;
        if (const auto m = mtime(pf); !seen_ || m != mtime_) {
            seen_ = true;
            mtime_ = m;
            std::string error;
            if (!m) params_.reset();
            else if (auto p = load_params(pf.string(), error)) params_ = p;
            else log_line(error);  // keep the previous one; it stops being used when it gets old
        }
        return params_ ? &*params_ : nullptr;
    }

    Options o_;
    StreamTail i5_, i1_, book_, list_, events_;
    Market market_;
    KalshiBooks books_{false};  // the recorder's files: its gap events, not sequence numbers, say what was lost
    ParamsLog log_;
    bool use_log_ = false;
    std::optional<Params> params_;
    std::optional<fs::file_time_type> mtime_;
    bool seen_ = false;
};

Options parse(int argc, char** argv) {
    Options o;
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".";
    o.data = home + "/recorder/data/raw";
    o.params = home + "/paper/data/publisher/forecast.json";
    o.tape = home + "/engine/data";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
            return argv[++i];
        };
        if (a == "--data") o.data = value();
        else if (a == "--params") o.params = value();
        else if (a == "--params-log") o.params_log = value();
        else if (a == "--tape") o.tape = value();
        else if (a == "--print") o.print = true;
        else if (a == "--seconds") o.seconds = std::stoll(value());
        else if (a == "--replay") {
            o.replay_ms = parse_iso(value());
            if (o.replay_ms < 0) throw std::invalid_argument("--replay needs a time like 2026-12-28T21:00:00Z");
        } else throw std::invalid_argument("unknown option " + a);
    }
    return o;
}

// A replay, as fast as it can go: one step per simulated second.
int replay(const Options& o) {
    Engine engine(o);
    const int64_t start = o.replay_ms - o.replay_ms % 1000;
    engine.start(start);
    std::unique_ptr<TapeWriter> tape;
    if (!o.print) tape = std::make_unique<TapeWriter>(o.tape);
    const int64_t seconds = o.seconds > 0 ? o.seconds : 60;
    for (int64_t now = start; now < start + seconds * 1000 && !stopping; now += 1000) {
        engine.catch_up(now);
        const Snapshot s = engine.step(now);
        const int64_t ns = now * 1'000'000;
        if (tape) {
            tape->write(ns, tape_line(s, ns));
            tape->tick(ns);
        } else {
            std::cout << tape_line(s, ns) << '\n';
        }
        if (now % 60'000 == 0) log_line(iso(now) + " " + Engine::summary(s));
    }
    std::cout.flush();
    if (tape) {
        tape->finish();
        log_line("wrote " + std::to_string(tape->lines()) + " tape lines; last file " + tape->current_file());
    }
    log_line(engine.book_health());
    return 0;
}

int live(const Options& o) {
    Engine engine(o);
    engine.start(wall_ms());
    std::unique_ptr<TapeWriter> tape;
    if (!o.print) tape = std::make_unique<TapeWriter>(o.tape);
    const int64_t began = wall_ms();
    int64_t last = -1;
    log_line("pricing each second; tape " + (tape ? o.tape + "/engine_tape" : std::string("to stdout")));
    while (!stopping) {
        // 150 ms after each second; the second itself is priced with what had arrived by then.
        const int64_t now = wall_ms();
        std::this_thread::sleep_for(std::chrono::milliseconds(1000 - now % 1000 + 150));
        const int64_t second = wall_ms() / 1000 * 1000;
        if (second == last) continue;
        last = second;
        if (o.seconds > 0 && second - began >= o.seconds * 1000) break;
        engine.catch_up(second);
        const Snapshot s = engine.step(second);
        const int64_t ns = wall_ms() * 1'000'000;
        if (tape) {
            tape->write(ns, tape_line(s, ns));
            tape->tick(ns);
        } else {
            std::cout << tape_line(s, ns) << '\n' << std::flush;
        }
        if (second % 60'000 == 0) log_line(Engine::summary(s));
    }
    if (tape) tape->finish();
    log_line("stopped");
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    Options o;
    try {
        o = parse(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\nusage: kalshi_engine [--replay TIME] [--seconds N] [--print] [--data DIR] [--params FILE] "
                     "[--params-log FILE] [--tape DIR]\n";
        return 2;
    }
    std::signal(SIGINT, [](int) { stopping = true; });
    std::signal(SIGTERM, [](int) { stopping = true; });
    try {
        return o.replay_ms >= 0 ? replay(o) : live(o);
    } catch (const std::exception& e) {
        log_line(std::string("stopping: ") + e.what());
        return 1;
    }
}
