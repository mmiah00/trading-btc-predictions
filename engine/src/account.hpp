#pragma once
// The engine's live view of its Kalshi account (TRADING-MECHANISM Sections 6 and 9): the private channels on the
// engine's own WebSocket, checked against Kalshi's REST records, plus the order groups and the kill switch.
//
//   start   the restart procedure: the kill switch (Cancel All, trigger every order group, check nothing is left),
//           then delete the old order groups; connect and subscribe to fill, user_orders, market_positions and
//           order_group_updates; then rebuild orders, fills, positions, cash and groups from Kalshi and compare them
//           with the journal
//   after   the same check after every reconnect (subscriptions don't survive one, and nothing in most of these
//           channels shows a missed message), after a gap in order_group_updates, and every minute
//   groups  one order group per event, made when the event's first order needs one (group_for), with a limit of
//           `group_limit` contracts per window; deleted once the event has settled. The quoting engine sets the limit
//           from the basis (plan Decision 95): the most one order could take, so only fills beyond it trigger the group
//   kill    the kill switch while running: the account halts until a person restarts the engine
//
//   cash    with reconcile_cash, the cash check (reconcile.hpp): at start, then about hourly while nothing rests, the
//           shard's cash must be what Kalshi's fills, settlements and transfers since the last reading explain. A
//           difference is checked again two minutes later; if it is still there, it stays until the engine restarts
//           (and the start checks again from the same reading). With accept_cash, the start takes the cash as it is.
//
// ready() is the gate for new orders: connected, subscribed, checked since the last connect, nothing unexplained, no
// order group triggered, and not halted. Outside the start, a difference must show in two checks in a row before it
// counts, since a fill can reach Kalshi's positions a moment before the journal, or the reverse. Activity that isn't
// the engine's (an order placed by hand) and a triggered group count at once, until the engine restarts.
#include "account_state.hpp"
#include "reconcile.hpp"
#include "sync.hpp"
#include "ws.hpp"
#include <functional>
#include <optional>
#include <set>

class Account {
public:
    Account(asio::io_context& io, asio::ssl::context& tls, Rest& rest, const Signer* signer, Ledger& ledger, int64_t shard = 2,
            std::chrono::seconds every = std::chrono::seconds(60));
    Account(const Account&) = delete;
    Account& operator=(const Account&) = delete;

    std::function<void(const std::string&)> log;   // each event, one line
    int64_t group_limit = 1;   // contracts per event and window: at least the most one E9-M order can take
    bool reconcile_cash = false;   // the cash check; the quoting engine sets it
    bool accept_cash = false;      // at start, take the shard's cash as it is: the owner has looked into a difference

    // The restart procedure. True when the account is ready to trade. With cancel_resting false (to watch an account
    // without touching it) resting orders and order groups are left alone.
    asio::awaitable<bool> start(bool cancel_resting = true, std::chrono::seconds wait = std::chrono::seconds(15));
    // The REST rebuild and comparison, now. True when nothing differs.
    asio::awaitable<bool> check();
    // The ID of the order group for an event's orders, made on first use. nullopt when the account is halted or a
    // group has triggered, or Kalshi didn't make one: the order must then not be sent.
    asio::awaitable<std::optional<std::string>> group_for(const std::string& event);
    // The kill switch while running. The account stays halted, and ready() false, until the engine restarts.
    asio::awaitable<CancelAll> kill(const std::string& why);
    // Drops the connection, as a network fault would (for tests): it reconnects by itself and checks.
    void drop_connection(const std::string& why) { socket_.reconnect(why); }
    // Closes the connection and stops checking. Destroy the Account only once stopped() is true.
    void stop();
    bool stopped() const { return !socket_.running() && tasks_ == 0 && !checking_; }

    bool ready() const;
    const std::string& halted() const { return halted_; }
    const AccountState& state() const { return state_; }
    std::optional<int64_t> cash_cents() const { return cash_; }
    const std::vector<std::string>& problems() const { return problems_; }   // what the latest check found
    const std::string& cash_problem() const { return cash_problem_; }        // a cash difference that stays
    int checks() const { return checks_; }
    const KalshiSocket& socket() const { return socket_; }

private:
    asio::awaitable<bool> check(bool definitive);
    asio::awaitable<void> keep_checking();
    asio::awaitable<void> delete_settled_groups(int64_t now_s);
    asio::awaitable<void> check_cash(bool definitive);
    void spawn_check();   // a check in the background, counted in tasks_
    void say(const std::string& line) {
        if (log) log(line);
    }

    asio::io_context& io_;
    Rest& rest_;
    Ledger& ledger_;
    int64_t shard_;
    std::chrono::seconds every_;
    AccountState state_;
    KalshiSocket socket_;
    std::optional<int64_t> cash_;
    std::vector<std::string> problems_, previous_;
    std::string halted_, cash_problem_;
    int64_t cash_checked_ms_ = 0, cash_retry_ms_ = 0;   // the last cash check, and a second look due after a difference
    std::set<std::string> making_;   // events whose group is being made
    bool checked_ = false, checking_ = false, started_ = false, stopping_ = false, check_pending_ = false;
    int checks_ = 0;
    int tasks_ = 0;   // background checks and the checking loop, still pending
    asio::steady_timer timer_;
};
