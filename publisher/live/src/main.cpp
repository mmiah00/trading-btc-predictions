// The dashboard's live publisher (dashboard-build-plan.md, milestone 7). Runs on the server beside the recorder and
// paper trading, reads only their files, and sends the page its messages through the Worker (/publish):
//   forecast  every second: the model's settlement distribution (publisher/forecast.R), centered on the exchanges'
//             price: the middle of Kraken's, Gemini's and Bitstamp's
//   tick      every 10 seconds: the exchanges' price
//   history   every 5 minutes: the exchanges' price over the past 24 hours
// The page never gets the settlement index Kalshi relays (it needs a licence to show; docs/APPROVALS.md). Paper
// trading and the engine still center on it, so the page's center can differ from theirs by a few dollars.
//   signals   every minute: the past day's settled paper trades (publisher/reports.R)
// It never shares a process with trading and connects out only, so nothing on the site can reach it.
//
//   where_btc_publisher                       publish to RELAY_URL with PUBLISH_TOKEN (and CF_ACCESS_CLIENT_ID/SECRET)
//   where_btc_publisher --print --replay 2026-12-27T15:04:00Z --seconds 600
//                                             print 10 minutes of a replay of old files, one message per line, as
//                                             fast as it can
//   where_btc_publisher --replay 2026-12-27T15:04:00Z
//                                             publish a replay of old files at their own pace (for a local relay)
// Options: --data DIR    the recorder's files (default ~/recorder/data/raw)
//          --state DIR   forecast.json and signals.json (default ~/paper/data/publisher)
#include "forecast.hpp"
#include "market.hpp"
#include "messages.hpp"
#include "relay.hpp"
#include "tail.hpp"
#include "util.hpp"
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
constexpr int64_t kCenterMaxAgeNs = 10'000'000'000;  // as predict.R does with the index: an older price isn't used

struct Options {
    std::string data, state;
    int64_t replay_ms = -1, seconds = -1;
    bool print = false;
};

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// When a file was last changed; nullopt if it isn't there. (The file clock's epoch is in 2174, so its counts are
// negative today and can't double as "missing".)
std::optional<fs::file_time_type> mtime(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    return t;
}

// Whether a whole `period` boundary lies after `last` and at or before `now`.
bool due(int64_t last, int64_t now, int64_t period) { return last < 0 || now / period != last / period; }

class Publisher {
public:
    explicit Publisher(const Options& o)
        : state_(o.state), kraken_(o.data, "kraken_bbo"), gemini_(o.data, "gemini_bbo"), bitstamp_(o.data, "bitstamp_book") {}

    // Reads the recorder's files up to `now_ms`: a day of Kraken's quotes for the 24-hour line (its first day of
    // points is Kraken's price alone; Bitstamp's book is too big to read a day of at each start), a little of the
    // rest.
    void start(int64_t now_ms) {
        kraken_.start_at(now_ms - Market::kKeepMs);
        for (auto* t : {&gemini_, &bitstamp_}) t->start_at(now_ms - 120'000);
        catch_up(now_ms * 1'000'000);
        log_line("read the recorder's files: price " +
                 (market_.exchange_price(now_ms * 1'000'000, nullptr, kCenterMaxAgeNs) ? std::string("fresh") : "not fresh") + ", " +
                 std::to_string(market_.exchange_history(now_ms).size()) + " history points");
    }

    void catch_up(int64_t until_ns) {
        kraken_.poll(until_ns, [&](int64_t r, std::string_view l) { market_.quote(Venue::Kraken, r, l); });
        gemini_.poll(until_ns, [&](int64_t r, std::string_view l) { market_.quote(Venue::Gemini, r, l); });
        bitstamp_.poll(until_ns, [&](int64_t r, std::string_view l) { market_.quote(Venue::Bitstamp, r, l); });
    }

    // Records the exchanges' price for second `now_ms`, every second whether or not anything is sent.
    void sample(int64_t now_ms) { market_.sample(now_ms, kCenterMaxAgeNs); }

    // The messages due at `now_ms`, a whole second. `everything` after (re)connecting, so the relay has the full state.
    std::vector<std::string> step(int64_t now_ms, bool everything) {
        reload(now_ms);
        std::vector<std::string> out;
        const int64_t now_ns = now_ms * 1'000'000;
        if (everything || due(last_history_, now_ms, Market::kStepMs)) {
            auto points = market_.exchange_history(now_ms);
            if (!points.empty()) out.push_back(history_message(now_ms, points)), last_history_ = now_ms;
        }
        if ((everything || due(last_signals_, now_ms, 60'000)) && signals_) out.push_back(*signals_), last_signals_ = now_ms;
        if (auto center = market_.exchange_price(now_ns, nullptr, kCenterMaxAgeNs)) {
            // Without a fresh price there is no forecast at all, so the page says "Delayed".
            last_forecast_ = make_forecast(params_ ? &*params_ : nullptr, *center, now_ms, market_.exchange_window(now_ms));
            out.push_back(forecast_message(last_forecast_));
        } else {
            last_forecast_ = {};
        }
        if (everything || due(last_tick_, now_ms, 10'000)) {
            if (auto price = market_.exchange_price(now_ns, &venues_)) out.push_back(tick_message(now_ms, *price, market_.exchange_change24h_pct(now_ms))), last_tick_ = now_ms;
        }
        return out;
    }

    // One line a minute for the journal.
    std::string summary(int64_t now_ms) const {
        std::ostringstream s;
        const int64_t c = market_.newest_quote_ns();
        s << "price " << (c ? std::to_string((now_ms * 1'000'000 - c) / 1'000'000'000) + " s old" : "missing");
        s << "; forecast " << (last_forecast_.quantiles.empty() ? "off" : "v" + last_forecast_.version + " " + last_forecast_.engine);
        if (params_) s << " (model run " << (now_ms - params_->made_ms) / 1000 << " s ago)";
        s << "; price from " << venues_ << " exchanges; signals " << (signals_ ? "ready" : "missing");
        return s.str();
    }

private:
    // Picks up a new forecast.json or signals.json when R replaces it.
    void reload(int64_t now_ms) {
        const fs::path pf = fs::path(state_) / "forecast.json", sf = fs::path(state_) / "signals.json";
        if (const auto m = mtime(pf); !params_seen_ || m != params_mtime_) {
            params_seen_ = true;
            params_mtime_ = m;
            std::string error;
            if (!m) params_.reset();
            else if (auto p = load_params(pf.string(), error)) params_ = p;
            else log_line(error);  // keep the previous one; it stops being used when it gets old
        }
        if (const auto m = mtime(sf); !signals_seen_ || m != signals_mtime_) {
            signals_seen_ = true;
            signals_mtime_ = m;
            std::ifstream in(sf);
            std::stringstream text;
            text << in.rdbuf();
            if (auto msg = in ? signals_message(text.str()) : std::nullopt) signals_ = msg;
            else if (m) log_line(sf.string() + " is not valid JSON; keeping the previous signals");
        }
        (void)now_ms;
    }

    std::string state_;
    Market market_;
    StreamTail kraken_, gemini_, bitstamp_;
    std::optional<Params> params_;
    std::optional<std::string> signals_;
    std::optional<fs::file_time_type> params_mtime_, signals_mtime_;
    bool params_seen_ = false, signals_seen_ = false;
    int64_t last_history_ = -1, last_signals_ = -1, last_tick_ = -1;
    int venues_ = 0;
    Forecast last_forecast_;
};

Options parse(int argc, char** argv) {
    Options o;
    const std::string home = env("HOME");
    o.data = home + "/recorder/data/raw";
    o.state = home + "/paper/data/publisher";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
            return argv[++i];
        };
        if (a == "--data") o.data = value();
        else if (a == "--state") o.state = value();
        else if (a == "--print") o.print = true;
        else if (a == "--seconds") o.seconds = std::stoll(value());
        else if (a == "--replay") {
            o.replay_ms = parse_iso(value());
            if (o.replay_ms < 0) throw std::invalid_argument("--replay needs a time like 2026-12-27T15:04:00Z");
        } else throw std::invalid_argument("unknown option " + a);
    }
    return o;
}

// A replay, as fast as it can go: one step per simulated second.
int print_replay(const Options& o) {
    Publisher pub(o);
    const int64_t start = o.replay_ms - o.replay_ms % 1000;
    pub.start(start);
    const int64_t seconds = o.seconds > 0 ? o.seconds : 60;
    for (int64_t now = start; now < start + seconds * 1000; now += 1000) {
        pub.catch_up(now * 1'000'000 + 150'000'000);
        for (auto& m : pub.step(now, now == start)) std::cout << m << '\n';
        if (now % 60'000 == 0) log_line(iso(now) + ": " + pub.summary(now));
    }
    std::cout.flush();
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    Options o;
    try {
        o = parse(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\nusage: where_btc_publisher [--print] [--replay TIME] [--seconds N] [--data DIR] [--state DIR]\n";
        return 2;
    }
    if (o.replay_ms >= 0 && o.print) return print_replay(o);

    RelayConfig cfg{env("RELAY_URL"), env("PUBLISH_TOKEN"), env("CF_ACCESS_CLIENT_ID"), env("CF_ACCESS_CLIENT_SECRET")};
    if (!o.print) {
        if (cfg.site.empty() || cfg.token.size() < 32) {
            std::cerr << "RELAY_URL and PUBLISH_TOKEN (32 characters or more) are needed; or use --print\n";
            return 2;
        }
        try {
            parse_site(cfg.site);
        } catch (const std::exception& e) {
            std::cerr << e.what() << "\n";
            return 2;
        }
    }

    asio::io_context io;
    asio::ssl::context tls(asio::ssl::context::tls_client);
    tls.set_default_verify_paths();
    asio::signal_set signals(io, SIGINT, SIGTERM);
    signals.async_wait([&](auto, int) { log_line("stopping"); io.stop(); });

    // The publisher's clock: the wall clock, or a replay's, which runs at the same pace from its start.
    const int64_t offset = o.replay_ms >= 0 ? (o.replay_ms - o.replay_ms % 1000) - (wall_ms() - wall_ms() % 1000) : 0;
    auto clock = [offset] { return wall_ms() + offset; };
    Publisher pub(o);
    pub.start(clock());
    bool everything = true;
    std::unique_ptr<Relay> relay;
    if (!o.print) {
        relay = std::make_unique<Relay>(io, tls, cfg, [&] { everything = true; });
        relay->start();
    }
    const int64_t began = wall_ms();
    int64_t last_sent = 0;
    asio::co_spawn(io, [&]() -> asio::awaitable<void> {
        asio::steady_timer timer(io);
        int64_t last = -1;
        for (;;) {
            // 150 ms after each second, so this second's quotes have had a moment to arrive.
            const int64_t now = wall_ms();
            timer.expires_after(std::chrono::milliseconds(1000 - now % 1000 + 150));
            co_await timer.async_wait(asio::use_awaitable);
            const int64_t t = clock();
            const int64_t second = t - t % 1000;
            if (second == last) continue;
            last = second;
            if (o.seconds > 0 && wall_ms() - began >= o.seconds * 1000) {
                io.stop();
                co_return;
            }
            pub.catch_up(t * 1'000'000);
            pub.sample(second);
            if (!relay || relay->open()) {  // while it isn't, nothing is sent; the full state goes out on connecting
                for (auto& m : pub.step(second, everything)) {
                    if (relay) relay->send(std::move(m));
                    else std::cout << m << '\n' << std::flush;
                }
                everything = false;
            }
            if (second % 60'000 == 0) {
                const uint64_t sent = relay ? relay->sent() : 0;
                std::string net;
                if (relay && relay->open()) net = "; " + std::to_string(sent - last_sent) + " messages sent this minute, " + std::to_string(relay->rejected()) + " rejected in all";
                else if (relay) net = "; not connected to the relay";
                log_line(pub.summary(second) + net);
                last_sent = sent;
            }
        }
    }, asio::detached);
    io.run();
    return 0;
}
