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

// Exchanges whose messages only need sorting into streams. Their trade IDs are not
// consecutive, so lost messages cannot be detected; disconnects are still logged.
class SimpleFeed : public Feed {
public:
    struct Rule { std::string_view contains; const char* stream; };  // first match wins
    SimpleFeed(Context& ctx, Config cfg, std::vector<std::string> subscribe, std::vector<Rule> rules, const char* other)
        : Feed(ctx, std::move(cfg)), subscribe_(std::move(subscribe)), rules_(std::move(rules)), other_(other) {}

protected:
    void on_connect() override { for (auto& s : subscribe_) send(s); }
    void on_message(int64_t, std::string&&) override;
    // Returns true if the message was handled and should not be recorded.
    virtual bool control(const std::string&) { return false; }

private:
    std::vector<std::string> subscribe_;
    std::vector<Rule> rules_;
    const char* other_;
};

class Bitstamp : public SimpleFeed {
public:
    explicit Bitstamp(Context& ctx);
protected:
    bool control(const std::string&) override;
};

class CryptoCom : public SimpleFeed {
public:
    explicit CryptoCom(Context& ctx);
protected:
    bool control(const std::string&) override;
private:
    simdjson::ondemand::parser parser_;
};

// Gemini, LMAX Digital, and Bullish (which serves quotes and trades on separate connections).
std::vector<std::unique_ptr<Feed>> make_simple_feeds(Context& ctx);
