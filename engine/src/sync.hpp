#pragma once
// Kalshi's REST records brought into the journal (TRADING-MECHANISM Section 6): look orders up rather than resend,
// record fills the journal is missing, and check that the kill switch left nothing resting. Shared by kalshi_demo
// and Account. A failed request throws, except where a function says otherwise.
#include "kalshi_json.hpp"
#include "ledger.hpp"
#include "rest.hpp"
#include <optional>
#include <string>
#include <vector>

bool http_ok(const HttpReply& r);
asio::awaitable<void> sleep_for(std::chrono::milliseconds d);

// An order Kalshi may or may not have, found by our client ID among the orders on its market.
asio::awaitable<std::optional<OrderUpdate>> find_by_client_id(Rest& rest, const std::string& ticker, const std::string& cid);

// Brings one order up to date. An unknown order that Kalshi still doesn't have a minute later never reached it.
// Returns false when Kalshi's report didn't fit our record (Kalshi's is kept).
asio::awaitable<bool> refresh(Rest& rest, Ledger& ledger, const std::string& cid);

// Records fills on our orders that the journal doesn't have yet; returns how many.
asio::awaitable<int> sync_fills(Rest& rest, Ledger& ledger);

// Every open order refreshed, then fills; events that settled more than 10 minutes ago, with nothing left open on
// them, are forgotten (with Ledger::keep_until_result, those with fills only once their result is recorded). Returns
// the orders whose report didn't fit.
asio::awaitable<std::vector<std::string>> sync_orders(Rest& rest, Ledger& ledger);

// Resting orders at Kalshi, ours or not.
asio::awaitable<std::vector<OrderUpdate>> resting_at_kalshi(Rest& rest);

// Positions on markets that haven't settled.
asio::awaitable<std::vector<PositionUpdate>> positions_at_kalshi(Rest& rest);

// Cash on one exchange shard, in cents; nullopt if unreadable.
asio::awaitable<std::optional<int64_t>> shard_cash(Rest& rest, int64_t shard);

// Cancels one order. The market's ticker lets Kalshi route the cancel to the order's exchange shard: without it the
// cancel goes to shard 0 and gets 404 while the order rests on (KXBTCD's) shard 2. Never throws; check the reply.
asio::awaitable<HttpReply> cancel_order(Rest& rest, const std::string& order_id, const std::string& ticker);

// Pushes a resting order's expiry to `expire_s`, keeping its price, size and place in the queue (kalshi_json.hpp). The
// ticker in the body routes it to the order's shard. Never throws; check the reply.
asio::awaitable<HttpReply> amend_expiry(Rest& rest, const Order& o, int64_t expire_s);

// Kalshi's exchange status: true when trading is active, nullopt if it couldn't be read.
asio::awaitable<std::optional<bool>> trading_active(Rest& rest);

// One shard's cash to the micro-dollar; nullopt if unreadable. Never throws.
asio::awaitable<std::optional<int64_t>> shard_cash_e6(Rest& rest, int64_t shard);
// The account's fills, settlements and shard transfers from about `since_ms` on (a day earlier, since Kalshi's time
// filters don't say what they filter on; reconcile_cash picks out its window). Throw if a page can't be read.
asio::awaitable<std::vector<FillUpdate>> fills_since(Rest& rest, int64_t since_ms);
asio::awaitable<std::vector<Settlement>> settlements_since(Rest& rest, int64_t since_ms);
asio::awaitable<std::vector<Transfer>> transfers_since(Rest& rest, int64_t since_ms);

// One market's status and result (GET /markets/{ticker}); nullopt if it couldn't be read. Never throws.
asio::awaitable<std::optional<MarketResult>> market_result(Rest& rest, const std::string& ticker);
// The account's settlements on one market (GET /portfolio/settlements?ticker=); nullopt if they couldn't be read.
// Never throws.
asio::awaitable<std::optional<std::vector<Settlement>>> settlements_for(Rest& rest, const std::string& ticker);

// The calling key as Kalshi lists it (GET /api_keys, matched on the key's ID), to check its permissions before real
// orders (trading_key_problem). When it can't be found, `error` says why. Never throws.
struct KeyLookup {
    std::optional<ApiKey> key;
    std::string error;
};
asio::awaitable<KeyLookup> own_key(Rest& rest, const std::string& key_id);

// Order groups (kalshi_json.hpp). A request on an existing group must name its shard. These never throw except
// list_groups; check the replies.
asio::awaitable<HttpReply> create_group(Rest& rest, int64_t contracts, int64_t shard);
asio::awaitable<std::vector<OrderGroup>> list_groups(Rest& rest);
asio::awaitable<std::optional<OrderGroup>> get_group(Rest& rest, const std::string& id);
asio::awaitable<HttpReply> trigger_group(Rest& rest, const std::string& id, int64_t shard);
asio::awaitable<HttpReply> reset_group(Rest& rest, const std::string& id, int64_t shard);
asio::awaitable<HttpReply> delete_group(Rest& rest, const std::string& id, int64_t shard);
// Deletes every order group on the account (which cancels their orders); returns how many. Throws if the list
// can't be read.
asio::awaitable<int> delete_all_groups(Rest& rest);

// The kill switch (TRADING-MECHANISM Section 9): Cancel All, then trigger every order group so Kalshi refuses new
// orders in them, then check, and cancel whatever is left one by one (three rounds). `left` is what still rests at
// the end: 0 means it worked.
struct CancelAll {
    int http_status = 0;
    int64_t took_ms = 0;
    size_t left = 0;
    int rounds = 0;
    int groups_triggered = 0;
    std::string group_error;   // a group that couldn't be listed or triggered
};
asio::awaitable<CancelAll> cancel_all(Rest& rest, Ledger& ledger);
