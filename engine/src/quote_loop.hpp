#pragma once
// E9-M's orders, sent (quoter.hpp decides them). Each tick, on the io_context thread, it asks the Quoter what to do
// and runs that request in a coroutine of its own; while a request is in flight the ticks only log. Every order goes
// through the risk gate and is written to the journal before it is sent, in its event's order group (Account), and an
// unclear answer is looked up, never resent (TRADING-MECHANISM Section 6).
//
// Kalshi's exchange status is read every 30 seconds; an old or unreadable status counts as not trading. Stopping
// waits for the request in flight, then runs the kill switch, so nothing is left resting.
#include "account.hpp"
#include "quoter.hpp"
#include "risk.hpp"
#include <cstdio>
#include <functional>
#include <string>

class QuoteLoop {
public:
    QuoteLoop(asio::io_context& io, Rest& rest, Ledger& ledger, Account& account, Quoter quoter, RiskGate gate,
              const std::string& log_path);
    ~QuoteLoop();
    QuoteLoop(const QuoteLoop&) = delete;
    QuoteLoop& operator=(const QuoteLoop&) = delete;

    std::function<void(const std::string&)> log;   // each event, one line

    // Starts reading the exchange status.
    void start();
    // One decision at `s`; feed_connected is the market feed's WebSocket.
    void tick(const Snapshot& s, bool feed_connected);
    // Waits for the request in flight, then cancels everything on the account. True when nothing is left resting.
    asio::awaitable<bool> stop();
    bool stopped() const { return !busy_ && tasks_ == 0; }

    // What stops a quote now, or what rests ("" before the first tick).
    const std::string& state() const { return state_; }

private:
    asio::awaitable<void> run(QuoteAction a, std::string head);   // head: the log line's start, from the snapshot
    asio::awaitable<std::string> place(const QuoteAction& a);
    asio::awaitable<std::string> cancel(const QuoteAction& a);
    asio::awaitable<std::string> renew(const QuoteAction& a);
    asio::awaitable<void> status_loop();
    void write(const std::string& line);
    void say(const std::string& line) {
        if (log) log(line);
    }

    asio::io_context& io_;
    Rest& rest_;
    Ledger& ledger_;
    Account& account_;
    Quoter quoter_;
    RiskGate gate_;
    std::FILE* file_ = nullptr;
    asio::steady_timer timer_;
    bool busy_ = false, stopping_ = false;
    int tasks_ = 0;
    std::optional<bool> trading_;
    int64_t trading_ms_ = 0;   // when the status was last read
    std::string state_;
    int64_t state_logged_ms_ = 0;
};
