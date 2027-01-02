// kalshi_live: the few commands that may touch Kalshi's real exchange (plan Decisions 85 and 88). On the server it runs
// with the engine's own trading key in ~/.kalshi-trade (key_id, private_key.pem), made on Kalshi with only the read
// and write::trade permissions: it can place and cancel orders, but it can't move money or make keys, and it can be
// revoked at any time. With --venue demo it does the same on the demo exchange with play money, as a rehearsal.
//
// On production (the default), commands that write need --real-money, and the latency probe sends orders only after
// Kalshi's own list of the account's keys shows this key with read and write::trade and no other write permission
// (trading_key_problem, kalshi_json.hpp). Every order passes the risk gate and is written to the journal before it is
// sent, as everywhere in the engine. A request that gets no reply is looked up, never resent.
#include "account.hpp"
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "money.hpp"
#include "probe.hpp"
#include "rest.hpp"
#include "risk.hpp"
#include "sync.hpp"
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <openssl/rand.h>
#include <set>

namespace fs = std::filesystem;
namespace http = beast::http;
using namespace std::chrono_literals;

static const char* usage =
    "usage: kalshi_live [--venue prod|demo] [--key-dir DIR] [--dir DIR] [--real-money] COMMAND\n"
    "  check-key               the key's permissions as Kalshi lists them and whether it may trade for the engine; the\n"
    "                          cash on each shard; resting orders (sends nothing)\n"
    "  balance                 cash in total and on each shard\n"
    "  orders                  resting orders at Kalshi, the probe's or not\n"
    "  latency-probe [CYCLES]  the cancel-latency probe (plan Decision 85): CYCLES times (default 300, about 10\n"
    "                          minutes), a 1c YES bid far below the best bid, then its cancel; every 10th cycle the\n"
    "                          order group is triggered instead. Prints the median and 95th percentile of each\n"
    "                          request's reply and of the private feed's report, and writes every one to a CSV\n"
    "  cancel-all              the kill switch: every resting order on the account canceled, every order group\n"
    "                          triggered, then a check that nothing rests\n"
    "  fund-shard DOLLARS      move cash from shard 0 to shard 2, where KXBTCD trades. Needs a key with the\n"
    "                          write::transfer permission, which the trading key doesn't have: give --key-dir\n"
    "  make-trading-key PUBLIC_KEY_FILE [NAME]\n"
    "                          register a public key (PEM) as a new key with only the read and write::trade\n"
    "                          permissions; prints its ID. Its private half stays where it was made. Needs a key with\n"
    "                          the full write permission: give --key-dir\n"
    "  revoke-key KEY_ID       delete a key for good (needs the full write permission too)\n"
    "Options: --venue      prod (the default: real money) or demo (play money)\n"
    "         --key-dir    the key (default ~/.kalshi-trade on prod, ~/.kalshi-demo on demo)\n"
    "         --dir        the journal and the probe's CSVs (default ~/engine/data/live on prod)\n"
    "         --real-money needed on prod by every command that writes\n";

static constexpr int64_t kxbtcd_shard = 2;

namespace {

struct App {
    asio::io_context& io;
    asio::ssl::context& tls;
    Rest& rest;
    const Signer& signer;
    Ledger& ledger;
    std::string dir;
    bool prod = true;
};

std::string dollars(int64_t cents) {
    char b[32];
    std::snprintf(b, sizeof b, "%s$%lld.%02lld", cents < 0 ? "-" : "", (long long)(std::llabs(cents) / 100), (long long)(std::llabs(cents) % 100));
    return b;
}

std::string random_hex(int bytes) {
    unsigned char r[16];
    if (bytes > 16 || RAND_bytes(r, bytes) != 1) throw std::runtime_error("no random bytes");
    std::string s;
    char b[3];
    for (int i = 0; i < bytes; ++i) {
        std::snprintf(b, sizeof b, "%02x", r[i]);
        s += b;
    }
    return s;
}

std::string uuid4() {
    std::string h = random_hex(16);
    h[12] = '4';
    h[16] = "89ab"[std::strtol(h.substr(16, 1).c_str(), nullptr, 16) & 3];
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
}

// UTC time as `format` gives it (strftime).
std::string utc(int64_t ms, const char* format) {
    std::time_t s = std::time_t(ms / 1000);
    std::tm t{};
    gmtime_r(&s, &t);
    char b[40];
    std::strftime(b, sizeof b, format, &t);
    return b;
}

std::string reply_text(const HttpReply& r) {
    if (!r.status) return r.error.empty() ? "no reply" : r.error;
    const std::string code = reply_code(r.body);
    return "HTTP " + std::to_string(r.status) + (code.empty() ? "" : " " + code);
}

std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
    return s.empty() ? "none" : s;
}

bool ours(const std::string& client_order_id) { return client_order_id.starts_with("probe-"); }

asio::awaitable<int> balance(Rest& rest) {
    auto r = co_await rest.call(http::verb::get, "/portfolio/balance");
    if (!http_ok(r)) {
        std::fprintf(stderr, "could not read the balance: %s\n", reply_text(r).c_str());
        co_return 1;
    }
    auto c = parse_balance(r.body);
    if (!c) {
        std::fprintf(stderr, "unexpected reply to GET /portfolio/balance\n");
        co_return 1;
    }
    std::printf("Cash on the %s account: %s.", rest.venue().name.c_str(), dollars(*c).c_str());
    for (int64_t s = 0; s < 5; ++s)
        if (auto b = parse_shard_balance(r.body, s); b && *b) std::printf(" Shard %lld: %s%s.", (long long)s, dollars(*b).c_str(), s == kxbtcd_shard ? " (KXBTCD)" : "");
    std::printf("\n");
    co_return 0;
}

asio::awaitable<int> orders(App& a) {
    auto left = co_await resting_at_kalshi(a.rest);
    if (left.empty()) std::printf("No resting orders at Kalshi.\n");
    for (auto& u : left)
        std::printf("  %-28s %-8s remaining %s  %s\n", u.ticker.c_str(), u.status.c_str(), money::count_str(u.remaining_e2).c_str(),
                    ours(u.client_order_id) ? "(the probe's)" : "(not the probe's)");
    co_return 0;
}

asio::awaitable<int> check_key(App& a) {
    const KeyLookup k = co_await own_key(a.rest, a.signer.key_id());
    if (!k.key) {
        std::printf("Kalshi doesn't show this key: %s.\n", k.error.c_str());
        co_return 1;
    }
    std::printf("Key \"%s\" (%s) on the %s account. Permissions: %s.\n", k.key->name.c_str(), k.key->key_type.c_str(),
                a.rest.venue().name.c_str(), join(k.key->scopes).c_str());
    const std::string why = trading_key_problem(*k.key);
    if (why.empty()) std::printf("It may trade for the engine: it can place and cancel orders, but can't move money or make keys.\n");
    else std::printf("It may not trade for the engine: %s.\n", why.c_str());
    co_await balance(a.rest);
    co_await orders(a);
    co_return 0;
}

asio::awaitable<int> kill_switch(App& a) {
    const CancelAll c = co_await cancel_all(a.rest, a.ledger);
    std::printf("Cancel-all: HTTP %d in %lld ms; %d order groups triggered%s.\n", c.http_status, (long long)c.took_ms, c.groups_triggered,
                c.group_error.empty() ? "" : (" (" + c.group_error + ")").c_str());
    if (c.left) {
        std::fprintf(stderr, "ORDERS ARE STILL RESTING after the kill switch (%zu): check the account on Kalshi's website.\n", c.left);
        co_return 1;
    }
    std::printf("No resting orders left.\n");
    co_return 0;
}

asio::awaitable<int> fund_shard(Rest& rest, const std::string& amount) {
    auto c = money::parse(amount, 2);
    if (!c || *c <= 0) {
        std::fputs(usage, stderr);
        co_return 2;
    }
    auto before = co_await shard_cash(rest, kxbtcd_shard);
    auto r = co_await rest.call(http::verb::post, "/portfolio/intra_exchange_instance_transfer", transfer_body(0, kxbtcd_shard, *c, uuid4()));
    if (!http_ok(r)) {
        std::fprintf(stderr, "Kalshi refused the transfer: %s%s\n", reply_text(r).c_str(),
                     r.status == 403 ? " (this key can't move money: use one with write::transfer)" : "");
        co_return 1;
    }
    std::printf("Transfer of %s to shard %lld accepted; Kalshi applies it shortly.\n", dollars(*c).c_str(), (long long)kxbtcd_shard);
    for (int k = 0; k < 10; ++k) {
        co_await sleep_for(1s);
        auto now = co_await shard_cash(rest, kxbtcd_shard);
        if (now && before && *now != *before) {
            std::printf("Shard %lld now holds %s.\n", (long long)kxbtcd_shard, dollars(*now).c_str());
            co_return 0;
        }
    }
    std::printf("Not visible after 10 seconds; run `balance` again in a minute.\n");
    co_return 0;
}

// A new key with only read and write::trade, from a public key made where the private one will stay (the server).
asio::awaitable<int> make_trading_key(Rest& rest, const std::string& file, const std::string& name) {
    std::ifstream in(file);
    const std::string pem((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        std::fprintf(stderr, "cannot read %s\n", file.c_str());
        co_return 1;
    }
    // Never send a private key anywhere.
    if (pem.find("PRIVATE KEY") != std::string::npos) {
        std::fprintf(stderr, "refused: %s holds a private key; give the public key (openssl pkey -in private_key.pem -pubout)\n", file.c_str());
        co_return 1;
    }
    if (pem.find("-----BEGIN PUBLIC KEY-----") == std::string::npos) {
        std::fprintf(stderr, "refused: %s isn't a PEM public key (-----BEGIN PUBLIC KEY-----)\n", file.c_str());
        co_return 1;
    }
    const HttpReply r = co_await rest.call(http::verb::post, "/api_keys", api_key_body(name, pem, {"read", "write::trade"}));
    const std::string id = http_ok(r) ? parse_api_key_created(r.body) : "";
    if (id.empty()) {
        std::fprintf(stderr, "Kalshi didn't make the key: %s%s\n", reply_text(r).c_str(),
                     r.status == 403 ? " (this key can't make keys: use one with the full write permission)" : "");
        co_return 1;
    }
    std::printf("Made key \"%s\" on the %s account with only read and write::trade. Its ID:\n%s\n"
                "Put that line in key_id beside the private key, then run check-key there.\n",
                name.c_str(), rest.venue().name.c_str(), id.c_str());
    co_return 0;
}

asio::awaitable<int> revoke_key(Rest& rest, const std::string& id) {
    if (id.empty() || id.find_first_of("/?# ") != std::string::npos) {
        std::fputs(usage, stderr);
        co_return 2;
    }
    const HttpReply r = co_await rest.call(http::verb::delete_, "/api_keys/" + id);
    if (!http_ok(r)) {
        std::fprintf(stderr, "Kalshi didn't delete the key: %s\n", reply_text(r).c_str());
        co_return 1;
    }
    std::printf("Key deleted on the %s account; it can no longer sign requests.\n", rest.venue().name.c_str());
    co_return 0;
}

// ---- The cancel-latency probe (plan Decision 85). On production the 1c bid rests only where the best YES bid is 30c
// or more (probe_strike), so it sits 29 ticks or more behind it.

// Lines from the account's private feed, with when each arrived.
struct Lines {
    struct Seen {
        int64_t ns = 0;
        std::string line;
    };
    std::vector<Seen> seen;
    // When the first line from index `from` on that `match` accepts arrived, waiting up to `wait` for it.
    asio::awaitable<std::optional<int64_t>> wait(size_t from, std::function<bool(const std::string&)> match, std::chrono::milliseconds wait) {
        const int64_t deadline = wall_ns() + std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count();
        for (;;) {
            for (size_t k = from; k < seen.size(); ++k)
                if (match(seen[k].line)) co_return seen[k].ns;
            if (wall_ns() >= deadline) co_return std::nullopt;
            co_await sleep_for(5ms);
        }
    }
};

struct Timings {
    std::ofstream csv;
    std::map<std::string, std::vector<double>> reply, feed;   // by what
    std::vector<double> cold;                                 // replies on a new connection
    std::map<std::string, int> failed;                        // by what Kalshi said
    int requests = 0;

    void row(int cycle, const char* what, const std::string& ticker, const HttpReply& r, std::optional<int64_t> feed_ns,
             const std::string& detail) {
        ++requests;
        const bool ok = http_ok(r);
        const double rest_ms = r.status && r.sent_ns ? (r.recv_ns - r.sent_ns) / 1e6 : NAN;
        const double ws_ms = feed_ns && r.sent_ns ? (*feed_ns - r.sent_ns) / 1e6 : NAN;
        if (ok) reply[what].push_back(rest_ms);
        else ++failed[std::string(what) + " " + (detail.empty() ? reply_text(r) : detail)];
        if (ok && !std::isnan(ws_ms)) feed[what].push_back(ws_ms);
        if (ok && !r.reused) cold.push_back(rest_ms);
        char b[64];
        csv << (r.sent_ns ? r.sent_ns : wall_ns()) / 1'000'000 << ',' << cycle << ',' << what << ',' << ticker << ',' << r.status << ',';
        if (!std::isnan(rest_ms)) { std::snprintf(b, sizeof b, "%.2f", rest_ms); csv << b; }
        csv << ',';
        if (!std::isnan(ws_ms)) { std::snprintf(b, sizeof b, "%.2f", ws_ms); csv << b; }
        std::string d = detail;
        std::replace(d.begin(), d.end(), ',', ';');
        csv << ',' << (r.reused ? 1 : 0) << ',' << d << '\n';
        csv.flush();
    }
};

bool stop_asked = false;

asio::awaitable<int> latency_probe(App& a, int cycles) {
    asio::signal_set signals(a.io, SIGINT, SIGTERM);
    signals.async_wait([](const boost::system::error_code& ec, int) {
        if (ec) return;
        stop_asked = true;
        std::printf("Stopping after this cycle...\n");
    });
    struct Cleanup {
        asio::signal_set& s;
        ~Cleanup() { s.cancel(); }
    } cleanup{signals};

    // 1. The key (on the demo exchange a key that fails the check only gets a note), the exchange, the cash.
    {
        const KeyLookup k = co_await own_key(a.rest, a.signer.key_id());
        const std::string why = k.key ? trading_key_problem(*k.key) : k.error;
        if (!why.empty() && a.prod) {
            std::fprintf(stderr, "refused: %s\n", why.c_str());
            co_return 1;
        }
        if (!why.empty()) std::printf("note: on production this key would be refused: %s.\n", why.c_str());
        else std::printf("Key \"%s\": it can place and cancel orders, but can't move money or make keys.\n", k.key->name.c_str());
    }
    const auto active = co_await trading_active(a.rest);
    if (!active || !*active) {
        std::fprintf(stderr, "refused: %s\n", active ? "Kalshi's trading isn't active now" : "Kalshi's exchange status couldn't be read");
        co_return 1;
    }
    co_await sync_orders(a.rest, a.ledger);   // an earlier run's orders brought up to date
    const auto cash0 = co_await shard_cash(a.rest, kxbtcd_shard);
    if (!cash0) {
        std::fprintf(stderr, "the cash on shard %lld couldn't be read\n", (long long)kxbtcd_shard);
        co_return 1;
    }
    if (*cash0 < 10) {
        std::fprintf(stderr, "refused: shard %lld, where KXBTCD trades, holds %s; move cash there first (fund-shard)\n", (long long)kxbtcd_shard,
                     dollars(*cash0).c_str());
        co_return 1;
    }
    int64_t cash = *cash0;
    RiskGate gate;
    gate.set_basis(cash);
    size_t others = 0;
    for (const auto& u : co_await resting_at_kalshi(a.rest))
        if (!ours(u.client_order_id)) ++others;
    if (others) std::printf("note: %zu resting orders on the account aren't the probe's; they are left alone.\n", others);

    // 2. The private feed, without touching anything already on the account.
    Lines lines;
    std::string gid;
    std::set<std::string> said;
    Account acc(a.io, a.tls, a.rest, &a.signer, a.ledger, kxbtcd_shard);
    acc.log = [&](const std::string& l) {
        lines.seen.push_back({wall_ns(), l});
        // The probe's own routine reports are timed, not printed; each check finding is printed once.
        if ((l.starts_with("order probe-") && l.find("did not fit") == std::string::npos) ||
            (l.starts_with("order group ") && (gid.empty() || l.starts_with("order group " + gid))) ||
            l.starts_with("check: the journal agrees") || (l.starts_with("check: order group") && l.find("triggered") != std::string::npos))
            return;
        if (l.starts_with("check: ") && !said.insert(l).second) return;
        std::printf("  account: %s\n", l.c_str());
    };
    auto stop_account = [&]() -> asio::awaitable<void> {
        acc.stop();
        for (int k = 0; k < 200 && !acc.stopped(); ++k) co_await sleep_for(50ms);
    };
    const bool ready = co_await acc.start(false);
    if (!acc.state().subscribed()) {
        std::fprintf(stderr, "the private feed didn't start: %s\n", acc.problems().empty() ? "" : acc.problems()[0].c_str());
        co_await stop_account();
        co_return 1;
    }
    if (!ready) std::printf("note: the account's check found the differences above; the probe goes on, since it touches only its own orders.\n");

    // 3. The order group every probe order rests in, with a limit of 1 contract.
    const HttpReply g = co_await create_group(a.rest, 1, kxbtcd_shard);
    gid = http_ok(g) ? parse_order_group_created(g.body) : "";
    if (gid.empty()) {
        std::fprintf(stderr, "the order group couldn't be made: %s\n", reply_text(g).c_str());
        co_await stop_account();
        co_return 1;
    }

    fs::create_directories(a.dir);
    const int64_t began_ms = wall_ns() / 1'000'000;
    const std::string csv_path = a.dir + "/latency_" + (a.prod ? "" : "demo_") + utc(began_ms, "%Y%m%dT%H%M%SZ") + ".csv";
    Timings t;
    t.csv.open(csv_path);
    t.csv << kProbeHeader << '\n' << std::flush;
    std::printf("Probing from here to Kalshi's %s exchange (%s): %d cycles, one every 2 seconds. Ctrl-C stops it cleanly.\n",
                a.rest.venue().name.c_str(), a.rest.venue().rest_host.c_str(), cycles);

    // 4. The cycles.
    // The demo exchange's books are thin (often a single strike with a bid), so there the best bid need only be 5c.
    const int64_t min_bid_e4 = a.prod ? 3000 : 500;
    std::optional<Quote> q;
    int picked = -100, cash_read = 1, errors = 0, errors_in_row = 0, fills = 0, done = 0;
    std::string why_stopped;
    auto pick = [&]() -> asio::awaitable<bool> {
        const int64_t now_s = wall_ns() / 1'000'000'000;
        auto r = co_await a.rest.call(http::verb::get, "/markets?series_ticker=KXBTCD&status=open&limit=1000&min_close_ts=" +
                                                           std::to_string(now_s + 15 * 60) + "&max_close_ts=" + std::to_string(now_s + 3 * 3600));
        if (!http_ok(r)) co_return false;
        q = probe_strike(parse_markets(r.body, nullptr), wall_ns() / 1'000'000, 15 * 60'000, min_bid_e4);
        co_return q.has_value();
    };
    for (int c = 1; c <= cycles && !stop_asked; ++c) {
        const int64_t cycle_ns = wall_ns();
        if (!q || c - picked >= 20 || q->close_ms - cycle_ns / 1'000'000 < 10 * 60'000) {
            bool found = co_await pick();
            for (int k = 0; k < 10 && !found && !stop_asked; ++k) {
                std::printf("No strike with a YES bid of %lldc or more on the next event; looking again in 30 seconds.\n",
                            (long long)(min_bid_e4 / 100));
                for (int w = 0; w < 30 && !stop_asked; ++w) co_await sleep_for(1s);
                if (!stop_asked) found = co_await pick();
            }
            if (!found) {
                why_stopped = stop_asked ? "" : "no strike with a YES bid of " + std::to_string(min_bid_e4 / 100) + "c or more for 5 minutes";
                break;
            }
            picked = c;
            std::printf("cycle %d: 1c YES bids on %s (best YES bid %lldc), which settles at %s UTC\n", c, q->ticker.c_str(),
                        (long long)(q->yes_bid_e4 / 100), utc(q->close_ms, "%H:%M").c_str());
        }
        if (c - cash_read >= 20)
            if (auto now = co_await shard_cash(a.rest, kxbtcd_shard)) {
                cash = *now;
                cash_read = c;
            }

        // Create: 1 contract, post-only, expiring within a minute, in the group.
        Intent i;
        i.client_id = "probe-" + std::to_string(wall_ns() / 1'000'000) + "-" + random_hex(3);
        i.ticker = q->ticker;
        i.event = q->event;
        i.side = Buy::Yes;
        i.price_e4 = 100;
        i.count_e2 = 100;
        i.rest = true;
        i.expire_s = std::min(wall_ns() / 1'000'000'000 + 60, q->close_ms / 1000 - 75);
        i.reason = "latency probe (Decision 85)";
        const Verdict v = gate.check(i, a.ledger.orders(), 0, cash);
        if (!v.ok) {
            why_stopped = "the risk check refused an order: " + v.why;
            break;
        }
        const std::string cid = i.client_id;
        a.ledger.add(i, wall_ns());
        a.ledger.sent(cid, wall_ns());
        const size_t cycle_from = lines.seen.size();
        size_t from = cycle_from;
        const HttpReply r = co_await a.rest.call(http::verb::post, "/portfolio/events/orders", create_order_body(i, gid));
        const Reply rep = classify(r.status, r.body);
        std::string oid;
        if (rep.kind == Reply::Accepted) {
            if (auto cr = parse_created(r.body)) {
                a.ledger.created(cid, cr->order_id, cr->fill_e2, cr->remaining_e2, wall_ns());
                oid = cr->order_id;
            } else {
                a.ledger.unknown(cid, wall_ns());
            }
        } else if (rep.kind == Reply::Unknown) {
            a.ledger.unknown(cid, wall_ns());
        } else {
            a.ledger.rejected(cid, rep.code.empty() ? "HTTP " + std::to_string(r.status) : rep.code, wall_ns());
        }
        const auto rested = oid.empty() ? std::nullopt : co_await lines.wait(from, [&](const std::string& l) { return l.starts_with("order " + cid + " resting"); }, 3s);
        t.row(c, "create", i.ticker, r, rested, oid.empty() ? reply_text(r) : "");
        if (oid.empty()) {
            ++errors;
            ++errors_in_row;
            std::printf("cycle %d: the order wasn't placed: %s\n", c, reply_text(r).c_str());
            if (rep.kind == Reply::Unknown)   // look it up, never resend; it expires within a minute anyway
                for (int k = 0; k < 3; ++k) {
                    co_await sleep_for(1s);
                    try {
                        co_await refresh(a.rest, a.ledger, cid);
                    } catch (const std::exception&) {
                    }
                    const Order* o = a.ledger.orders().find(cid);
                    if (!o || o->state != State::Unknown) break;
                }
            if (r.status == 429) co_await sleep_for(2s);
            if (errors_in_row >= 5 || errors >= 20) {
                why_stopped = "too many requests failed";
                break;
            }
        } else {
            errors_in_row = 0;
            co_await sleep_for(std::chrono::milliseconds(300 + std::rand() % 400));   // a moment on the book, as a quote would be
            from = lines.seen.size();
            auto canceled = [&](const std::string& l) { return l.starts_with("order " + cid + " canceled"); };
            if (c % 10 == 0) {
                // The order group's trigger: Kalshi cancels every order in it. Then the reset, so orders go in again.
                const HttpReply tr = co_await trigger_group(a.rest, gid, kxbtcd_shard);
                const auto gone = co_await lines.wait(from, canceled, 3s);
                t.row(c, "trigger", i.ticker, tr, gone, http_ok(tr) ? "" : reply_text(tr));
                const HttpReply rs = co_await reset_group(a.rest, gid, kxbtcd_shard);
                t.row(c, "reset", i.ticker, rs, std::nullopt, http_ok(rs) ? "" : reply_text(rs));
                if (!http_ok(tr) || !http_ok(rs)) why_stopped = "the order group couldn't be triggered or reset";
            } else {
                a.ledger.cancel_sent(cid, wall_ns());
                const HttpReply x = co_await cancel_order(a.rest, oid, i.ticker);
                const auto gone = co_await lines.wait(from, canceled, 3s);
                std::string detail = http_ok(x) ? "" : reply_text(x);
                if (!http_ok(x)) {
                    const Order* o = a.ledger.orders().find(cid);
                    if (o && o->filled_e2 > 0) detail += " (the order had filled)";   // nothing left to cancel
                    else ++errors;
                }
                t.row(c, "cancel", i.ticker, x, gone, detail);
            }
            // Make sure it's gone: the private feed said so, or ask Kalshi, and cancel it if it still rests.
            for (int k = 0; k < 3; ++k) {
                const Order* o = a.ledger.orders().find(cid);
                if (!o || terminal(o->state)) break;
                try {
                    co_await refresh(a.rest, a.ledger, cid);
                    o = a.ledger.orders().find(cid);
                    if (!o || terminal(o->state)) break;
                    if (o->state == State::Resting || o->state == State::Partial) co_await cancel_order(a.rest, oid, i.ticker);
                } catch (const std::exception&) {
                }
                co_await sleep_for(500ms);
            }
        }
        for (size_t k = cycle_from; k < lines.seen.size(); ++k)
            if (lines.seen[k].line.starts_with("fill " + cid + " ") && lines.seen[k].line.find("(seen already)") == std::string::npos) {
                ++fills;
                std::printf("cycle %d: the 1c bid filled: %s\n", c, lines.seen[k].line.c_str());
            }
        ++done;
        if (fills >= 3) why_stopped = "3 fills";
        if (!why_stopped.empty()) break;
        if (c % 50 == 0) std::printf("cycle %d done\n", c);
        const int64_t left_ms = 2000 - (wall_ns() - cycle_ns) / 1'000'000;
        if (left_ms > 0 && c < cycles) co_await sleep_for(std::chrono::milliseconds(left_ms));
    }

    // 5. Nothing of the probe's left resting, the group deleted, the journal brought up to date.
    std::vector<Order> open;   // copied first: the account's checks may change the journal while a cancel is sent
    for (const auto& [cid, o] : a.ledger.orders().all())
        if (ours(cid) && (o.state == State::Resting || o.state == State::Partial || o.state == State::CancelPending) && !o.order_id.empty())
            open.push_back(o);
    for (const auto& o : open) {
        if (o.state != State::CancelPending) a.ledger.cancel_sent(o.intent.client_id, wall_ns());
        co_await cancel_order(a.rest, o.order_id, o.intent.ticker);
    }
    const HttpReply del = co_await delete_group(a.rest, gid, kxbtcd_shard);
    co_await sleep_for(1s);
    size_t left = 0;
    std::optional<int64_t> cash1;
    try {
        co_await sync_orders(a.rest, a.ledger);
        co_await sync_fills(a.rest, a.ledger);
        for (const auto& u : co_await resting_at_kalshi(a.rest))
            if (ours(u.client_order_id)) ++left;
        cash1 = co_await shard_cash(a.rest, kxbtcd_shard);
    } catch (const std::exception& e) {
        std::printf("note: the final check couldn't read Kalshi's records: %s\n", e.what());
    }
    co_await stop_account();

    // 6. The summary.
    const int64_t ended_ms = wall_ns() / 1'000'000;
    std::printf("\nLatency probe on Kalshi's %s exchange (%s): %d cycles, %s to %s UTC%s.\n", a.rest.venue().name.c_str(),
                a.rest.venue().rest_host.c_str(), done, utc(began_ms, "%Y-%m-%d %H:%M:%S").c_str(), utc(ended_ms, "%H:%M:%S").c_str(),
                why_stopped.empty() ? (stop_asked ? ", stopped by hand" : "") : (", stopped: " + why_stopped).c_str());
    std::printf("Milliseconds from sending each request to its reply, and to the private feed's report:\n");
    std::printf("  %-8s %-6s %5s %8s %8s %8s\n", "", "", "n", "median", "95th", "max");
    for (const char* what : {"create", "cancel", "trigger", "reset"})
        for (int feed = 0; feed < 2; ++feed) {
            const auto& m = feed ? t.feed : t.reply;
            auto it = m.find(what);
            if (it == m.end()) continue;
            const LatencyStats s = latency_stats(it->second);
            std::printf("  %-8s %-6s %5zu %8.1f %8.1f %8.1f\n", feed ? "" : what, feed ? "feed" : "reply", s.n, s.median, s.p95, s.max);
        }
    const LatencyStats cold = latency_stats(t.cold);
    int failed = 0;
    std::string failures;
    for (const auto& [why, n] : t.failed) {
        failed += n;
        failures += (failures.empty() ? ": " : "; ") + why + (n > 1 ? " x" + std::to_string(n) : "");
    }
    std::printf("%d requests, %d failed%s.\n", t.requests, failed, failures.c_str());
    std::printf("%zu replies came on a new connection (TCP and TLS first)%s.\n", cold.n,
                cold.n ? (", median " + std::to_string(int(std::lround(cold.median))) + " ms").c_str() : "");
    std::printf("Fills: %d. Cash on shard %lld: %s at the start, %s at the end.\n", fills, (long long)kxbtcd_shard, dollars(*cash0).c_str(),
                cash1 ? dollars(*cash1).c_str() : "unknown");
    if (!http_ok(del)) std::printf("note: the order group wasn't deleted (%s); it holds no orders.\n", reply_text(del).c_str());
    if (left) std::printf("WARNING: %zu of the probe's orders still rest at Kalshi (each expires within a minute of being placed).\n", left);
    std::printf("Every request: %s\n", csv_path.c_str());
    co_return left || !why_stopped.empty() ? 1 : 0;
}

bool writes(const std::string& c) {
    return c == "latency-probe" || c == "cancel-all" || c == "fund-shard" || c == "make-trading-key" || c == "revoke-key";
}

asio::awaitable<int> run(App& a, std::vector<std::string> v) {
    const std::string c = v[0];
    const std::vector<std::string> args(v.begin() + 1, v.end());
    if (c == "check-key" && args.empty()) co_return co_await check_key(a);
    if (c == "balance" && args.empty()) co_return co_await balance(a.rest);
    if (c == "orders" && args.empty()) co_return co_await orders(a);
    if (c == "cancel-all" && args.empty()) co_return co_await kill_switch(a);
    if (c == "fund-shard" && args.size() == 1) co_return co_await fund_shard(a.rest, args[0]);
    if (c == "make-trading-key" && (args.size() == 1 || args.size() == 2))
        co_return co_await make_trading_key(a.rest, args[0], args.size() == 2 ? args[1] : "engine-trading");
    if (c == "revoke-key" && args.size() == 1) co_return co_await revoke_key(a.rest, args[0]);
    if (c == "latency-probe" && args.size() <= 1) {
        char* end = nullptr;
        const long n = args.empty() ? 300 : std::strtol(args[0].c_str(), &end, 10);
        if ((end && *end) || n < 1 || n > 5000) {
            std::fputs(usage, stderr);
            co_return 2;
        }
        co_return co_await latency_probe(a, int(n));
    }
    std::fputs(usage, stderr);
    co_return 2;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);   // each line as it happens, even into a pipe
    std::vector<std::string> v(argv + 1, argv + argc);
    const char* home_env = std::getenv("HOME");
    const std::string home = home_env ? home_env : ".";
    std::string venue = "prod", key_dir, dir;
    bool real_money = false;
    while (!v.empty() && v[0].starts_with("--")) {
        if (v[0] == "--real-money") {
            real_money = true;
            v.erase(v.begin());
            continue;
        }
        if (v.size() < 2 || (v[0] != "--venue" && v[0] != "--key-dir" && v[0] != "--dir")) {
            std::fputs(usage, stderr);
            return 2;
        }
        (v[0] == "--venue" ? venue : v[0] == "--key-dir" ? key_dir : dir) = v[1];
        v.erase(v.begin(), v.begin() + 2);
    }
    if (v.empty() || (venue != "prod" && venue != "demo")) {
        std::fputs(usage, stderr);
        return 2;
    }
    const bool prod = venue == "prod";
    if (prod && writes(v[0]) && !real_money) {
        std::fprintf(stderr, "refused: %s writes to your real Kalshi account; add --real-money to mean it\n", v[0].c_str());
        return 2;
    }
    if (!prod && real_money) {
        std::fprintf(stderr, "--real-money goes with the production exchange, not the demo\n");
        return 2;
    }
    if (key_dir.empty()) key_dir = home + (prod ? "/.kalshi-trade" : "/.kalshi-demo");
    if (dir.empty()) dir = prod ? home + "/engine/data/live" : std::string(ENGINE_DATA_DIR) + "/live_demo";
    try {
        Signer signer(key_dir + "/key_id", key_dir + "/private_key.pem");
        fs::create_directories(dir);
        Ledger ledger(dir + "/journal.jsonl");
        if (ledger.skipped()) std::printf("note: %zu unreadable journal lines skipped (cut short by a crash)\n", ledger.skipped());
        asio::io_context io(1);
        asio::ssl::context tls(asio::ssl::context::tls_client);
        tls.set_default_verify_paths();
        // On production, commands that only read get a read-only venue: nothing but GET can leave.
        KalshiVenue venue_v = prod ? prod_trading_venue() : demo_venue();
        if (prod && !writes(v[0])) venue_v.read_only = true;
        Rest rest(tls, venue_v, &signer);
        App a{io, tls, rest, signer, ledger, dir, prod};
        int code = 1;
        asio::co_spawn(io, run(a, v), [&](std::exception_ptr e, int c) {
            code = c;
            if (e) try {
                    std::rethrow_exception(e);
                } catch (const std::exception& x) {
                    std::fprintf(stderr, "error: %s\n", x.what());
                    code = 1;
                }
        });
        io.run();
        return code;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
