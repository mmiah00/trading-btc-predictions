#pragma once
// Request bodies and replies for Kalshi's V2 order API (docs.kalshi.com, checked December 27, 2026).
// Prices are YES-price dollar strings ("0.1800"); counts are strings with two decimals ("1.00").
#include "orders.hpp"
#include <optional>
#include <string>
#include <vector>

std::string json_quote(const std::string& s);

// POST /trade-api/v2/portfolio/events/orders. Taking: immediate_or_cancel. Resting: good_till_canceled, post_only,
// with an expiry. Every order is canceled by Kalshi if trading pauses, and never trades against our own orders.
std::string create_order_body(const Intent& i, const std::string& order_group_id = "");

// POST /portfolio/events/orders/{order_id}/amend (AmendOrderV2, checked December 30, 2026): the order's own price and
// size with a new expiry. Kalshi keeps an order's place in the queue when only its expiry changes (or its size goes
// down); a new price or a larger size sends it to the back. count is the order's whole size: what has filled plus what
// should still rest. An amend that changes nothing is refused (AMEND_ORDER_NO_OP).
std::string amend_expiry_body(const Order& o, int64_t expire_s);
// Its reply (HTTP 200): {"order_id", "ts_ms", ...}. nullopt if unreadable.
struct Amended { std::string order_id; int64_t ts_ms = 0; };
std::optional<Amended> parse_amended(const std::string& body);
// Kalshi's error code in a reply body ("" if none).
std::string reply_code(const std::string& body);

// GET /exchange/status: {"exchange_active": true, "trading_active": true, ...}. True only when both are; nullopt if
// unreadable.
std::optional<bool> parse_trading_active(const std::string& body);

// What an HTTP reply to a create means. http_status 0 means no reply (timeout or dropped connection).
struct Reply {
    enum Kind { Accepted, Rejected, Unknown, RateLimited, Paused } kind;
    std::string code;     // Kalshi's error code, if any
    std::string detail;   // and its details, e.g. "post only cross"
};
Reply classify(int http_status, const std::string& body);

struct Created { std::string order_id, client_order_id; int64_t fill_e2 = 0, remaining_e2 = 0; };
std::optional<Created> parse_created(const std::string& body);

struct OrderUpdate {
    std::string order_id, client_order_id, ticker, status;
    int64_t fill_e2 = 0, remaining_e2 = 0, kalshi_ms = 0;
};
// A user_orders WebSocket message: {"type": "user_order", "msg": {...}}.
std::optional<OrderUpdate> parse_user_order(const std::string& msg);
// GET /portfolio/orders. Sets *cursor to the next page's cursor (empty at the end).
std::vector<OrderUpdate> parse_orders_list(const std::string& body, std::string* cursor);

struct FillUpdate {
    std::string trade_id, order_id, client_order_id, ticker, book_side;
    int64_t count_e2 = 0, yes_price_e4 = 0, fee_e4 = 0, ts_ms = 0;
    // From GET /portfolio/fills (checked December 30, 2026): the side whose contracts the fill gave (a NO bid, sent
    // as a YES ask, fills with outcome_side "no" at no_price), the fee to the micro-dollar, and the exchange shard.
    std::string outcome_side;
    int64_t no_price_e4 = 0, fee_e6 = 0, exchange_index = -1;
};
// A fill WebSocket message: {"type": "fill", "msg": {...}}.
std::optional<FillUpdate> parse_fill(const std::string& msg);

// One market's position: contracts held (positive YES, negative NO) and money in micro-dollars (Kalshi sends
// six-decimal dollar strings).
struct PositionUpdate {
    std::string ticker;
    int64_t position_e2 = 0;
    int64_t cost_e6 = 0;       // what the contracts still held cost, without fees
    int64_t realized_e6 = 0;   // profit realized on this market
    int64_t fees_e6 = 0;       // fees paid on this market
};
// A market_positions WebSocket message: {"type": "market_position", "msg": {"market_ticker", "position_fp",
// "position_cost_dollars", "realized_pnl_dollars", "fees_paid_dollars", ...}}.
std::optional<PositionUpdate> parse_market_position(const std::string& msg);
// GET /portfolio/positions: {"market_positions": [{"ticker", "position_fp", "market_exposure_dollars", ...}], "cursor"}.
// The same numbers as the WebSocket message under other names. Sets *cursor.
std::vector<PositionUpdate> parse_positions(const std::string& body, std::string* cursor);

// Order groups (checked December 29, 2026). Once the contracts matched by a group's orders in a rolling window (15 s in
// production, 3 s on demo) exceed its limit, Kalshi cancels all its orders and refuses new ones in it until it is
// reset. A group lives on one exchange shard, and every request on an existing group must name that shard
// (exchange_index), or it goes to shard 0.
struct OrderGroup {
    std::string id;
    int64_t limit_e2 = 0, exchange_index = 0;
    bool triggered = false;            // Kalshi's is_auto_cancel_enabled
    std::vector<std::string> orders;   // its resting orders' IDs (in the reply for one group only)
};
// POST /portfolio/order_groups/create, with a limit in whole contracts.
std::string order_group_body(int64_t contracts, int64_t exchange_index);
// Its reply: the new group's ID, "" if unreadable.
std::string parse_order_group_created(const std::string& body);
// GET /portfolio/order_groups.
std::vector<OrderGroup> parse_order_groups(const std::string& body);
// GET /portfolio/order_groups/{id}, whose reply leaves the ID out: it is set from `id`.
std::optional<OrderGroup> parse_order_group(const std::string& body, const std::string& id);
// An order_group_updates WebSocket message. event_type: created, triggered, reset, deleted or limit_updated. Unlike
// the other private channels this one has sequence numbers.
struct GroupUpdate {
    std::string event_type, id;
    int64_t limit_e2 = 0, ts_ms = 0, sid = 0, seq = 0;
};
std::optional<GroupUpdate> parse_group_update(const std::string& msg);

// GET /markets: each strike's best YES bid and ask with their sizes (size 0 means nothing there). Sets *cursor.
struct Quote {
    std::string ticker, event, status;
    double strike = 0;
    int64_t close_ms = 0, yes_bid_e4 = 0, yes_ask_e4 = 0, bid_e2 = 0, ask_e2 = 0, exchange_index = -1;
};
std::vector<Quote> parse_markets(const std::string& body, std::string* cursor);

// GET /portfolio/balance: cash in cents, in total and on one exchange shard (an API order spends only the cash on its
// market's shard; KXBTCD is on shard 2). nullopt if unreadable or the shard is not listed.
std::optional<int64_t> parse_balance(const std::string& body);
std::optional<int64_t> parse_shard_balance(const std::string& body, int64_t exchange_index);

// POST /portfolio/intra_exchange_instance_transfer: move cash between shards of the primary account. Kalshi counts
// this amount in hundredths of a cent. transfer_id must be a UUID; resending the same one cannot move money twice.
std::string transfer_body(int64_t from_shard, int64_t to_shard, int64_t cents, const std::string& transfer_id);

// GET /portfolio/orders/{order_id}: {"order": {...}}.
std::optional<OrderUpdate> parse_order(const std::string& body);
// GET /portfolio/fills. These carry no client_order_id; match them to our orders by order_id. Sets *cursor.
std::vector<FillUpdate> parse_fills_list(const std::string& body, std::string* cursor);

// GET /markets/{ticker} (Get Market, spec 3.43.0, checked December 30, 2026): {"market": {"status", "result", ...}}.
// status is initialized, inactive, active, closed, determined, disputed, amended or finalized; result is "yes", "no",
// "scalar", or "" before the market is determined. nullopt if unreadable.
struct MarketResult { std::string ticker, status, result; };
std::optional<MarketResult> parse_market_result(const std::string& body);
// Whether YES won, once that counts: a "yes" or "no" result on a market that is determined, amended or finalized.
// nullopt otherwise (not determined yet, or disputed).
std::optional<bool> yes_won(const MarketResult& m);

// GET /portfolio/settlements (Get Settlements, checked December 30, 2026): {"settlements": [...], "cursor"}, one per
// settled market the account held, with counts as two-decimal strings and money as dollar strings. Sets *cursor.
struct Settlement {
    std::string ticker, event, result;   // result: market_result
    int64_t yes_e2 = 0, no_e2 = 0;       // yes_count_fp, no_count_fp
    int64_t yes_cost_e6 = 0, no_cost_e6 = 0, revenue_e6 = 0, fee_e6 = 0;   // yes/no_total_cost_dollars, revenue_dollars, fee_cost
    int64_t settled_ms = 0, exchange_index = -1;
};
std::vector<Settlement> parse_settlements(const std::string& body, std::string* cursor);
// What a settlement made: revenue less what the contracts cost and the fees, dollars x 1,000,000.
inline int64_t settlement_pnl_e6(const Settlement& s) { return s.revenue_e6 - s.yes_cost_e6 - s.no_cost_e6 - s.fee_e6; }

// GET /portfolio/intra_exchange_instance_transfers (Get Intra Account Transfers, checked December 30, 2026): cash moved
// between exchange shards, newest first, {"transfers": [{"transfer_id", "source", "destination", "source_exchange_shard",
// "destination_exchange_shard", "amount" (dollars), "status" (pending, complete, failed), "created_ts" (seconds)}],
// "cursor"}. Sets *cursor ("" at the end).
struct Transfer {
    std::string id, source, destination, status;
    int64_t from_shard = -1, to_shard = -1, amount_e6 = 0, created_ms = 0;
};
std::vector<Transfer> parse_transfers(const std::string& body, std::string* cursor);

// GET /portfolio/balance: one shard's cash from balance_breakdown, to the micro-dollar ("26.2814"). nullopt if
// unreadable or the shard isn't listed.
std::optional<int64_t> parse_shard_balance_e6(const std::string& body, int64_t exchange_index);

// GET /api_keys (Get API Keys, checked January 1, 2027): {"api_keys": [{"api_key_id", "name", "scopes": [...],
// "key_type": "rsa" or "ed25519", ...}]}, every key on the account. A key's scopes are fixed when it is made: read,
// write, and their children (read::portfolio_balance, write::trade, write::transfer, ...); a parent grants its children.
// A key made without scopes gets read and write, full access.
struct ApiKey {
    std::string id, name, key_type;
    std::vector<std::string> scopes;
};
std::vector<ApiKey> parse_api_keys(const std::string& body);
// Why a key may not trade real money for the engine (plan Decision 88), "" if it may. It must be able to read (orders,
// fills, positions, cash) and to trade (write::trade: orders and order groups), and nothing more that writes: not write
// itself, which also moves money between shards and makes keys, nor write::transfer or any other write permission.
std::string trading_key_problem(const ApiKey& k);
// POST /api_keys (Create API Key, checked January 1, 2027): registers a key whose private half stays where it was made,
// {"name", "public_key" (PEM), "scopes"}. The calling key needs the full write permission. Its reply (HTTP 201):
// {"api_key_id"}, "" if unreadable. DELETE /api_keys/{id} revokes one for good.
std::string api_key_body(const std::string& name, const std::string& public_key_pem, const std::vector<std::string>& scopes);
std::string parse_api_key_created(const std::string& body);

// "2026-12-27T21:30:10.123Z" as milliseconds since 1970 (0 if unreadable).
int64_t rfc3339_ms(const std::string& s);
