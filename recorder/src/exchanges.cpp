#include "exchanges.hpp"
#include "util.hpp"

static std::string gap_json(int64_t expected, int64_t got) {
    return "{\"channel\":\"trades\",\"expected\":" + std::to_string(expected) + ",\"got\":" + std::to_string(got) + "}";
}

void Coinbase::on_connect() {
    last_trade_ = 0;
    send(R"({"type":"subscribe","product_ids":["BTC-USD"],"channels":["matches","level2_batch","heartbeat"]})");
}

void Coinbase::on_message(int64_t t, std::string&& msg) {
    const char* stream = "coinbase_other";
    try {
        auto doc = parser_.iterate(msg.data(), msg.size(), msg.capacity());
        std::string_view type = doc["type"];
        if (type == "l2update" || type == "snapshot") stream = "coinbase_book";
        else if (type == "match" || type == "last_match") {
            stream = "coinbase_trade";
            int64_t id = doc["trade_id"];
            if (last_trade_ && id != last_trade_ + 1) {
                log_line("coinbase trade GAP");
                event("gap", gap_json(last_trade_ + 1, id));
            }
            last_trade_ = id;
        } else if (type == "heartbeat") return;  // only proves the connection is alive
        else if (type == "error") log_line("coinbase ERROR: " + msg);
    } catch (const simdjson::simdjson_error& e) {
        event("bad_message", json_quote(msg.substr(0, 2000)));
        return;
    }
    ctx_.writer.write(stream, t, conn(), std::move(msg));
}

void Kraken::on_connect() {
    last_trade_ = 0;
    send(R"({"method":"subscribe","params":{"channel":"trade","symbol":["BTC/USD"],"snapshot":false}})");
    send(R"({"method":"subscribe","params":{"channel":"ticker","symbol":["BTC/USD"],"event_trigger":"bbo"}})");
}

void Kraken::on_message(int64_t t, std::string&& msg) {
    const char* stream = "kraken_other";
    try {
        auto doc = parser_.iterate(msg.data(), msg.size(), msg.capacity());
        std::string_view ch;
        if (!doc["channel"].get(ch)) {
            if (ch == "heartbeat") return;
            if (ch == "ticker") stream = "kraken_bbo";
            else if (ch == "trade") {
                stream = "kraken_trade";
                for (auto tr : doc["data"]) {
                    int64_t id = tr["trade_id"];
                    if (last_trade_ && id != last_trade_ + 1) {
                        log_line("kraken trade GAP");
                        event("gap", gap_json(last_trade_ + 1, id));
                    }
                    last_trade_ = id;
                }
            }
        } else if (msg.find("\"success\":false") != std::string::npos) {
            log_line("kraken ERROR: " + msg);
        }
    } catch (const simdjson::simdjson_error& e) {
        event("bad_message", json_quote(msg.substr(0, 2000)));
        return;
    }
    ctx_.writer.write(stream, t, conn(), std::move(msg));
}

// ---- Feeds that only need sorting ----

void SimpleFeed::on_message(int64_t t, std::string&& msg) {
    if (control(msg)) return;
    const char* stream = other_;
    for (auto& r : rules_)
        if (msg.find(r.contains) != std::string::npos) { stream = r.stream; break; }
    if (stream == other_ && (msg.find("rror") != std::string::npos || msg.find("ERROR") != std::string::npos))
        log_line(cfg_.name + " ERROR: " + msg.substr(0, 300));
    ctx_.writer.write(stream, t, conn(), std::move(msg));
}

Bitstamp::Bitstamp(Context& ctx)
    : SimpleFeed(ctx, {"bitstamp", "ws.bitstamp.net", "/", nullptr, 15},
                 {R"({"event":"bts:subscribe","data":{"channel":"live_trades_btcusd"}})",
                  R"({"event":"bts:subscribe","data":{"channel":"order_book_btcusd"}})"},
                 {{"\"bts:", "bitstamp_other"}, {"\"order_book_btcusd\"", "bitstamp_book"}, {"\"live_trades_btcusd\"", "bitstamp_trade"}},
                 "bitstamp_other") {}

bool Bitstamp::control(const std::string& m) {
    if (m.find("bts:request_reconnect") == std::string::npos) return false;
    reconnect("requested by server");
    return true;
}

CryptoCom::CryptoCom(Context& ctx)
    : SimpleFeed(ctx, {"cryptocom", "stream.crypto.com", "/exchange/v1/market", nullptr, 45},
                 {R"({"id":1,"method":"subscribe","params":{"channels":["trade.BTC_USD","book.BTC_USD.10"]}})"},
                 {{"\"channel\":\"book\"", "cryptocom_book"}, {"\"channel\":\"trade\"", "cryptocom_trade"}}, "cryptocom_other") {}

bool CryptoCom::control(const std::string& m) {
    if (m.find("public/heartbeat") == std::string::npos) return false;
    // The server disconnects clients that do not echo the heartbeat ID within 5 seconds.
    simdjson::padded_string p(m);
    auto doc = parser_.iterate(p);
    int64_t id = 0;
    if (!doc["id"].get(id)) send("{\"id\":" + std::to_string(id) + ",\"method\":\"public/respond-heartbeat\"}");
    return true;
}

std::vector<std::unique_ptr<Feed>> make_simple_feeds(Context& ctx) {
    std::vector<std::unique_ptr<Feed>> v;
    v.push_back(std::make_unique<Bitstamp>(ctx));
    v.push_back(std::make_unique<CryptoCom>(ctx));
    v.push_back(std::make_unique<SimpleFeed>(
        ctx, Feed::Config{"gemini", "ws.gemini.com", "/", nullptr, 60},
        std::vector<std::string>{R"({"id":"1","method":"subscribe","params":["btcusd@bookTicker","btcusd@trade"]})"},
        std::vector<SimpleFeed::Rule>{{"\"B\":", "gemini_bbo"}, {"\"t\":", "gemini_trade"}}, "gemini_other"));
    v.push_back(std::make_unique<SimpleFeed>(
        ctx, Feed::Config{"lmax", "public-data-api.london-digital.lmax.com", "/v1/web-socket", nullptr, 30},
        std::vector<std::string>{R"({"type":"SUBSCRIBE","channels":[{"name":"ORDER_BOOK","instruments":["btc-usd"]},{"name":"TICKER","instruments":["btc-usd"]}]})"},
        std::vector<SimpleFeed::Rule>{{"\"type\":\"ORDER_BOOK\"", "lmax_book"}, {"\"type\":\"TICKER\"", "lmax_ticker"}}, "lmax_other"));
    v.push_back(std::make_unique<SimpleFeed>(
        ctx, Feed::Config{"bullish_quotes", "api.exchange.bullish.com", "/trading-api/v1/market-data/orderbook", nullptr, 60},
        std::vector<std::string>{R"({"jsonrpc":"2.0","type":"command","method":"subscribe","params":{"topic":"l1Orderbook","symbol":"BTCUSD"},"id":"1"})"},
        std::vector<SimpleFeed::Rule>{{"V1TALevel1", "bullish_bbo"}}, "bullish_other"));
    // Trades can be minutes apart; pings still detect a dead connection.
    v.push_back(std::make_unique<SimpleFeed>(
        ctx, Feed::Config{"bullish_trades", "api.exchange.bullish.com", "/trading-api/v1/market-data/trades", nullptr, 3600},
        std::vector<std::string>{R"({"jsonrpc":"2.0","type":"command","method":"subscribe","params":{"topic":"anonymousTrades","symbol":"BTCUSD"},"id":"1"})"},
        std::vector<SimpleFeed::Rule>{{"V1TAAnonymousTradeUpdate", "bullish_trade"}}, "bullish_other"));
    return v;
}
