#pragma once
#include "net.hpp"
#include <simdjson.h>

// BTC-USD trades and order book from Coinbase Exchange.
class Coinbase : public Feed {
public:
    explicit Coinbase(Context& ctx) : Feed(ctx, {"coinbase", "ws-feed.exchange.coinbase.com", "/", nullptr, 15}) {}

protected:
    void on_connect() override;
    void on_message(int64_t, std::string&&) override;

private:
    simdjson::ondemand::parser parser_;
    int64_t last_trade_ = 0;
};

// BTC/USD trades and best bid/ask from Kraken.
class Kraken : public Feed {
public:
    explicit Kraken(Context& ctx) : Feed(ctx, {"kraken", "ws.kraken.com", "/v2", nullptr, 15}) {}

protected:
    void on_connect() override;
    void on_message(int64_t, std::string&&) override;

private:
    simdjson::ondemand::parser parser_;
    int64_t last_trade_ = 0;
};
