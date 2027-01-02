// The engine's live loop (plan Decision 84): each second it prices every strike of the event settling next from the
// model's forecast and the relayed index, and writes the model tape (Decision 21, tape.hpp). It sends no orders unless
// told to quote: on the demo exchange, or on the real one only with --real-money and the engine's own trading key.
//
// Live, it takes Kalshi's books and the relayed index from its own WebSocket (--feed kalshi, market_feed.hpp), as
// they arrive. Without --quote its key only signs the connection, and the real exchange's address is read-only
// (rest.hpp). With
// --feed recorder it reads the recorder's files instead, as the dashboard publisher does: the recorder flushes them
// every 5 seconds, so inputs can be up to about 5 seconds late; the tape records each input's age. Replays always read
// the recorder's files and are exact: each second sees only what the recorder had received by then.
//
//   kalshi_engine --feed kalshi --key-dir DIR  live from its own feed: writes ~/engine/data/engine_tape/<date>/...
//   kalshi_engine --feed recorder              live from the recorder's files
//   kalshi_engine --replay 2026-12-28T21:00:00Z --seconds 3600 --params-log forecast_log.csv --print
//                                              a recorded hour, as fast as it can, one tape line per second on stdout
// Options: --key-dir DIR     the Kalshi key that signs the feed's connection (key_id, private_key.pem); required with
//                            --feed kalshi
//          --venue prod|demo the exchange whose data the feed follows (default prod)
//          --data DIR        the recorder's files (default ~/recorder/data/raw)
//          --params FILE     publisher/forecast.R's forecast.json, reread when it changes
//                            (default ~/paper/data/publisher/forecast.json)
//          --params-log FILE publisher/forecast.R's forecast_log.csv: each moment gets the forecast current then
//          --tape DIR        where the tape goes (default ~/engine/data); --print writes it to stdout instead
//
// Quoting (quote_loop.hpp): the engine also follows its account (account.hpp), and every 200 ms decides, for each
// strategy, whether to rest, renew or cancel its one order per event:
//   kalshi_engine --feed kalshi --venue demo --key-dir ~/.kalshi-demo --quote --journal FILE --releases FILE
//   kalshi_engine --feed kalshi --venue prod --key-dir ~/.kalshi-trade --quote --real-money --journal FILE ...
//          --real-money      quote on the real exchange (plan Decision 88). Before anything else the engine asks Kalshi
//                            for the account's keys and stops unless its key has read and write::trade and no other
//                            write permission (trading_key_problem, kalshi_json.hpp): a key that can place and cancel
//                            orders but can't move money or make keys. For use once the plan's Section 14
//                            prerequisites have passed
//          --strategies LIST e9m (the default), e10m, or e9m,e10m: E9-M's YES asks on far strikes, E10-M's bids on the
//                            favorite (plan Section 13). With both, the account may lose 8% of the basis on one event
//                            instead of 4% (Decision 94), and E10-M keeps off E9-M's strikes
//          --journal FILE    the order journal (ledger.hpp), replayed at start
//          --releases FILE   research/calendar/releases.csv: no quotes in hours with a scheduled release
//          --quote-log FILE  one CSV line per order action and change (default quote_log.csv beside the journal)
//          --accept-cash     take shard 2's cash as it is at start: only after the owner has looked into a cash
//                            difference the cash check found (account.hpp)
// At start, and when it stops, it cancels every resting order on the account and deletes its order groups: the account
// must be the engine's alone. Each strategy's loss stops (stops.hpp) and the cash check (reconcile.hpp) run while it
// quotes.
#include "feeds.hpp"
#include "kalshi_book.hpp"
#include "market_feed.hpp"
#include "params_log.hpp"
#include "quote_loop.hpp"
#include "sync.hpp"
#include "pricer.hpp"
#include "tape.hpp"
#include "util.hpp"
#include <algorithm>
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
    std::string data, params, params_log, tape, feed, key_dir, venue = "prod", journal, releases, quote_log;
    std::vector<std::string> strategies{"e9m"};
    int64_t replay_ms = -1, seconds = -1;
    bool print = false, quote = false, accept_cash = false, real_money = false;
};

std::optional<fs::file_time_type> mtime(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    return t;
}

// The forecast and the pricing; the books and the index come from the caller (the recorder's files or the feed).
class Engine {
public:
    explicit Engine(const Options& o) : o_(o) {
        if (!o.params_log.empty()) {
            std::string error;
            if (!log_.load(o.params_log, error)) throw std::runtime_error(error);
            use_log_ = true;
        }
    }

    Snapshot step(int64_t now_ms, const Market& market, const KalshiBooks& books) {
        const Params* p = nullptr;
        if (use_log_) p = log_.at(now_ms);
        else p = live_params();
        return price(now_ms, market, books, p);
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

    static std::string book_health(const KalshiBooks& b) {
        return std::to_string(b.gaps()) + " losses of book messages or inconsistent changes; " + std::to_string(b.jumps()) +
               " jumps in sequence numbers (Kalshi's acknowledgments are left out of the recorder's book files)";
    }

    static std::string feed_health(const MarketFeed& f) {
        const MarketFeedState& s = f.state();
        return "feed: " + std::to_string(f.socket().connections()) + " connection(s), " + std::to_string(s.messages()) + " messages, " +
               std::to_string(s.gaps()) + " gap(s) and " + std::to_string(s.snapshot_requests()) + " snapshot request(s), " +
               std::to_string(s.index_gaps()) + " index gap(s), " + std::to_string(s.errors()) + " error(s) from Kalshi, " +
               std::to_string(f.lists()) + " market lists; " + std::to_string(s.trusted()) + " of " + std::to_string(s.wanted().size()) +
               " books trusted";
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
        else if (a == "--feed") o.feed = value();
        else if (a == "--key-dir") o.key_dir = value();
        else if (a == "--venue") o.venue = value();
        else if (a == "--print") o.print = true;
        else if (a == "--quote") o.quote = true;
        else if (a == "--journal") o.journal = value();
        else if (a == "--releases") o.releases = value();
        else if (a == "--quote-log") o.quote_log = value();
        else if (a == "--accept-cash") o.accept_cash = true;
        else if (a == "--real-money") o.real_money = true;
        else if (a == "--strategies") {
            o.strategies.clear();
            std::stringstream list(value());
            for (std::string x; std::getline(list, x, ',');) {
                if (x != "e9m" && x != "e10m") throw std::invalid_argument("--strategies takes e9m, e10m or both, not " + x);
                if (std::find(o.strategies.begin(), o.strategies.end(), x) == o.strategies.end()) o.strategies.push_back(x);
            }
            if (o.strategies.empty()) throw std::invalid_argument("--strategies needs e9m, e10m or both");
        }
        else if (a == "--seconds") o.seconds = std::stoll(value());
        else if (a == "--replay") {
            o.replay_ms = parse_iso(value());
            if (o.replay_ms < 0) throw std::invalid_argument("--replay needs a time like 2026-12-28T21:00:00Z");
        } else throw std::invalid_argument("unknown option " + a);
    }
    if (o.replay_ms < 0 && o.feed != "kalshi" && o.feed != "recorder") throw std::invalid_argument("live, --feed must be kalshi or recorder");
    if (o.replay_ms >= 0 && !o.feed.empty() && o.feed != "recorder") throw std::invalid_argument("a replay reads the recorder's files");
    // No default key: on a laptop ~/.kalshi may hold a key that can trade.
    if (o.feed == "kalshi" && o.key_dir.empty()) throw std::invalid_argument("--feed kalshi needs --key-dir");
    if (o.venue != "prod" && o.venue != "demo") throw std::invalid_argument("--venue must be prod or demo");
    if (o.quote) {
        if (o.feed != "kalshi") throw std::invalid_argument("--quote needs --feed kalshi");
        // Real orders only when asked for in so many words, and with a key that passes the check at start.
        if (o.venue == "prod" && !o.real_money)
            throw std::invalid_argument("--quote on the production exchange trades real money: add --real-money, with the engine's trading key");
        if (o.journal.empty() || o.releases.empty()) throw std::invalid_argument("--quote needs --journal and --releases");
        if (o.quote_log.empty()) o.quote_log = (fs::path(o.journal).parent_path() / "quote_log.csv").string();
    }
    if (o.accept_cash && !o.quote) throw std::invalid_argument("--accept-cash goes with --quote");
    if (o.real_money && !(o.quote && o.venue == "prod")) throw std::invalid_argument("--real-money goes with --quote --venue prod");
    if (o.strategies != std::vector<std::string>{"e9m"} && !o.quote) throw std::invalid_argument("--strategies goes with --quote");
    return o;
}

// A replay, as fast as it can go: one step per simulated second.
int replay(const Options& o) {
    Engine engine(o);
    RecorderFeeds feeds(o.data);
    const int64_t start = o.replay_ms - o.replay_ms % 1000;
    feeds.start(start);
    std::unique_ptr<TapeWriter> tape;
    if (!o.print) tape = std::make_unique<TapeWriter>(o.tape);
    const int64_t seconds = o.seconds > 0 ? o.seconds : 60;
    for (int64_t now = start; now < start + seconds * 1000 && !stopping; now += 1000) {
        feeds.catch_up(now);
        const Snapshot s = engine.step(now, feeds.market(), feeds.books());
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
    log_line(Engine::book_health(feeds.books()));
    return 0;
}

int live_recorder(const Options& o) {
    Engine engine(o);
    RecorderFeeds feeds(o.data);
    feeds.start(wall_ms());
    std::unique_ptr<TapeWriter> tape;
    if (!o.print) tape = std::make_unique<TapeWriter>(o.tape);
    const int64_t began = wall_ms();
    int64_t last = -1;
    log_line("pricing each second from the recorder's files; tape " + (tape ? o.tape + "/engine_tape" : std::string("to stdout")));
    while (!stopping) {
        // 150 ms after each second; the second itself is priced with what had arrived by then.
        const int64_t now = wall_ms();
        std::this_thread::sleep_for(std::chrono::milliseconds(1000 - now % 1000 + 150));
        const int64_t second = wall_ms() / 1000 * 1000;
        if (second == last) continue;
        last = second;
        if (o.seconds > 0 && second - began >= o.seconds * 1000) break;
        feeds.catch_up(second);
        const Snapshot s = engine.step(second, feeds.market(), feeds.books());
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

// Live from the engine's own feed: one thread runs the WebSocket, the market list and the pricing each second.
int live_feed(const Options& o) {
    Engine engine(o);
    Signer signer(o.key_dir + "/key_id", o.key_dir + "/private_key.pem");
    asio::io_context io(1);
    asio::ssl::context tls(asio::ssl::context::tls_client);
    tls.set_default_verify_paths();
    // The real exchange's trading address only for real-money quoting; otherwise its read-only market data address.
    Rest rest(tls, o.venue == "demo" ? demo_venue() : o.real_money ? prod_trading_venue() : prod_data_venue(), &signer);
    MarketFeed feed(io, tls, rest, &signer);
    feed.log = [](const std::string& l) { log_line("feed: " + l); };
    std::unique_ptr<TapeWriter> tape;
    if (!o.print) tape = std::make_unique<TapeWriter>(o.tape);
    log_line("pricing each second from Kalshi's " + rest.venue().name + " (" + rest.venue().ws_host + "); tape " +
             (tape ? o.tape + "/engine_tape" : std::string("to stdout")));

    // Quoting: the account, the journal and the quote loop.
    std::unique_ptr<Ledger> ledger;
    std::unique_ptr<Account> account;
    std::unique_ptr<QuoteLoop> quoting;
    if (o.quote) {
        ledger = std::make_unique<Ledger>(o.journal);
        account = std::make_unique<Account>(io, tls, rest, &signer, *ledger);
        account->log = [](const std::string& l) { log_line("account: " + l); };
        account->reconcile_cash = true;
        account->accept_cash = o.accept_cash;
        const Schedule schedule(load_releases(o.releases));
        if (schedule.calendar_end() < wall_ms() / 1000 + 14 * 86400) throw std::runtime_error("the release calendar ends within two weeks");
        std::vector<Quoter> quoters;
        std::string names;
        for (const std::string& name : o.strategies) {
            QuoteSettings qs = name == "e10m" ? e10m_settings() : e9m_settings();
            if (o.venue == "demo") qs.daily_pause = std::make_pair(7 * 3600 + 45 * 60, 8 * 3600);
            names += (names.empty() ? "" : " and ") + qs.name;
            quoters.emplace_back(qs, schedule);
        }
        Limits limits;
        if (quoters.size() > 1) limits.account_event_pct = 8;   // both may hold a contract in the same hour (Decision 94)
        quoting = std::make_unique<QuoteLoop>(io, rest, *ledger, *account, std::move(quoters), RiskGate(limits), o.quote_log);
        quoting->log = [](const std::string& l) { log_line("quote: " + l); };
        log_line("quoting " + names + " on the " + rest.venue().name + " exchange; journal " + o.journal + " (" +
                 std::to_string(ledger->replayed()) + " lines replayed), quote log " + o.quote_log);
    }
    bool done = false, ticking = false;

    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            if (o.real_money) {
                const KeyLookup k = co_await own_key(rest, signer.key_id());
                const std::string why = k.key ? trading_key_problem(*k.key) : k.error;
                if (!why.empty()) throw std::runtime_error("this key may not trade real money: " + why);
                log_line("real money: key \"" + k.key->name + "\" can place and cancel orders, but can't move money or make keys");
            }
            co_await feed.start(std::chrono::seconds(0));
            if (quoting) {
                const bool ready = co_await account->start(true, std::chrono::seconds(15));
                log_line(ready ? "account ready" : "account not ready: no quotes until it is");
                quoting->start();
                ticking = true;
                asio::co_spawn(
                    io,
                    [&]() -> asio::awaitable<void> {
                        asio::steady_timer t(io);
                        while (!stopping && !done) {
                            t.expires_after(std::chrono::milliseconds(200));
                            co_await t.async_wait(asio::use_awaitable);
                            if (stopping || done) break;
                            const Snapshot s = engine.step(wall_ms(), feed.state().market(), feed.state().books());
                            quoting->tick(s, feed.socket().connected());
                        }
                        ticking = false;
                    },
                    asio::detached);
            }
            asio::steady_timer timer(io);
            const int64_t began = wall_ms();
            int64_t last = -1;
            bool trusted = false;
            while (!stopping) {
                // 150 ms after each second; the second itself is priced with what had arrived by then.
                const int64_t now = wall_ms();
                timer.expires_after(std::chrono::milliseconds(1000 - now % 1000 + 150));
                co_await timer.async_wait(asio::use_awaitable);
                const int64_t second = wall_ms() / 1000 * 1000;
                if (second == last) continue;
                last = second;
                if (o.seconds > 0 && second - began >= o.seconds * 1000) break;
                if (feed.state().all_trusted() != trusted) {
                    trusted = !trusted;
                    log_line(trusted ? "every wanted book trusted" : "not every wanted book is trusted");
                }
                const Snapshot s = engine.step(second, feed.state().market(), feed.state().books());
                const int64_t ns = wall_ms() * 1'000'000;
                if (tape) {
                    tape->write(ns, tape_line(s, ns));
                    tape->tick(ns);
                } else {
                    std::cout << tape_line(s, ns) << '\n' << std::flush;
                }
                if (second % 60'000 == 0) log_line(Engine::summary(s));
                if (second % 3'600'000 == 0) log_line(Engine::feed_health(feed));
            }
            done = true;
            log_line(Engine::feed_health(feed));
            if (quoting) {
                while (ticking) co_await sleep_for(std::chrono::milliseconds(20));
                if (!co_await quoting->stop()) log_line("ORDERS MAY STILL BE RESTING: check the account");
                account->stop();
                while (!account->stopped() || !quoting->stopped()) co_await sleep_for(std::chrono::milliseconds(20));
            }
            feed.stop();
            while (!feed.stopped()) co_await sleep_for(std::chrono::milliseconds(20));
        },
        [](std::exception_ptr e) {
            if (e) std::rethrow_exception(e);
        });
    io.run();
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
        std::cerr << e.what() << "\nusage: kalshi_engine --feed kalshi --key-dir DIR [--venue prod|demo] | --feed recorder | "
                     "--replay TIME\n       [--seconds N] [--print] [--data DIR] [--params FILE] [--params-log FILE] [--tape DIR]\n"
                     "       [--quote --journal FILE --releases FILE [--strategies e9m,e10m] [--quote-log FILE] [--accept-cash]\n"
                     "        [--real-money: quote on the production exchange, with the engine's trading key]]\n";
        return 2;
    }
    std::signal(SIGINT, [](int) { stopping = true; });
    std::signal(SIGTERM, [](int) { stopping = true; });
    try {
        return o.replay_ms >= 0 ? replay(o) : o.feed == "kalshi" ? live_feed(o) : live_recorder(o);
    } catch (const std::exception& e) {
        log_line(std::string("stopping: ") + e.what());
        return 1;
    }
}
