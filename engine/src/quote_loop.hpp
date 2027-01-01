#pragma once
// The maker strategies' orders, sent (quoter.hpp decides them). Each tick, on the io_context thread, it asks each
// strategy's Quoter what to do and runs that request in a coroutine of its own; while a strategy's request is in flight
// its ticks only log. Every order goes through the one risk gate and is written to the journal before it is sent, in
// its event's order group (Account), and an unclear answer is looked up, never resent (TRADING-MECHANISM Section 6).
// Nothing is awaited between an order's risk check and its journal entry, so each strategy's order is checked against
// the other's.
//
// Kalshi's exchange status is read every 30 seconds; an old or unreadable status counts as not trading. Stopping
// waits for the requests in flight, then runs the kill switch, so nothing is left resting.
//
// The loss stops (stops.hpp; plan Decisions 80, 93 and 94), each strategy's its own. Every 20 seconds, each settled
// event our orders filled on gets its markets' results from Kalshi, and each strategy's realized result there is
// written to the journal (which keeps the event until then), all at once, and given to the risk gate. Each tick checks
// every strategy's stops: a daily pause or a result long unknown cancels that strategy's resting order and blocks new
// ones, and so does its total stop, for good (the journal keeps it stopped after a restart). Once every strategy
// running is at its total stop, the kill switch runs, which halts the account until the engine restarts.
//
// A strategy that gives way to another (E10-M to E9-M, Decision 94) is kept off the markets the other holds in the
// event: with an order in the journal that is live or filled, or one being placed.
#include "account.hpp"
#include "quoter.hpp"
#include "risk.hpp"
#include "stops.hpp"
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

class QuoteLoop {
public:
    // One Quoter per strategy, each with its own prefix; `stops` gives every strategy's loss stops, each counting only
    // its own results.
    QuoteLoop(asio::io_context& io, Rest& rest, Ledger& ledger, Account& account, std::vector<Quoter> quoters, RiskGate gate,
              const std::string& log_path, StopSettings stops = {});
    ~QuoteLoop();
    QuoteLoop(const QuoteLoop&) = delete;
    QuoteLoop& operator=(const QuoteLoop&) = delete;

    std::function<void(const std::string&)> log;   // each event, one line

    // Starts reading the exchange status and looking up results.
    void start();
    // One decision per strategy at `s`; feed_connected is the market feed's WebSocket.
    void tick(const Snapshot& s, bool feed_connected);
    // Waits for the requests in flight, then cancels everything on the account. True when nothing is left resting.
    asio::awaitable<bool> stop();
    bool stopped() const { return !busy() && tasks_ == 0; }

private:
    struct Lane {
        Quoter quoter;
        StopSettings stop_set;
        StopState stop{};
        int64_t stop_checked_ms = 0;
        size_t stop_results = 0;
        bool stop_known = false;
        bool busy = false;        // a request in flight
        std::string placing{};    // the market of an order being placed, until the request ends
        std::string state{};      // what stops a quote now, or what rests
        int64_t state_logged_ms = 0;
        const std::string& name() const { return quoter.settings().name; }
        const std::string& prefix() const { return quoter.settings().prefix; }
    };

    asio::awaitable<void> run(size_t lane, QuoteAction a, std::string head);   // head: the log line's start, from the snapshot
    asio::awaitable<std::string> place(Lane& l, const QuoteAction& a);
    asio::awaitable<std::string> cancel(const QuoteAction& a);
    asio::awaitable<std::string> renew(Lane& l, const QuoteAction& a);
    asio::awaitable<void> status_loop();
    asio::awaitable<void> results_loop();
    asio::awaitable<void> resolve(const std::string& event);   // looks its markets up; records its results once all are known
    void check_stops(Lane& l, int64_t now_ms);
    // The markets of `event` held by the strategies `l` gives way to, and their names.
    void taken(const Lane& l, const std::string& event, QuoteGate& g) const;
    const Lane* lane(const std::string& strategy) const;
    bool busy() const;
    // The basis (plan Decision 95): the balance the limits, sizes and loss stops are shares of. `how` says where it came from.
    void apply_basis(int64_t cents, const std::string& how);
    asio::awaitable<void> total_stop(std::string why);   // the kill switch, once
    void write(const std::string& line);
    void say(const std::string& line) {
        if (log) log(line);
    }

    asio::io_context& io_;
    Rest& rest_;
    Ledger& ledger_;
    Account& account_;
    std::vector<Lane> lanes_;   // never resized after construction: coroutines hold references
    RiskGate gate_;
    std::FILE* file_ = nullptr;
    asio::steady_timer timer_;
    bool stopping_ = false, killing_ = false, killed_ = false;
    int tasks_ = 0;
    std::optional<bool> trading_;
    int64_t trading_ms_ = 0;   // when the status was last read
    asio::steady_timer results_timer_;
};
