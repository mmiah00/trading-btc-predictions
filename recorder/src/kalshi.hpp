#pragma once
#include "net.hpp"
#include <functional>
#include <map>
#include <set>
#include <simdjson.h>

inline constexpr const char* kKalshiWsHost = "external-api-ws.kalshi.com";
inline constexpr const char* kKalshiWsPath = "/trade-api/ws/v2";
inline constexpr const char* kKalshiRestHost = "external-api-read.kalshi.com";

class KalshiFeed : public Feed {
protected:
    using Feed::Feed;
    void on_connect() override { sids_.clear(); seq_.clear(); next_id_ = 1; }
    // Parses the envelope, tracks sids, and checks sequence numbers.
    void on_message(int64_t recv_ns, std::string&& msg) override;
    virtual void record(int64_t recv_ns, std::string_view type, std::string&& msg) = 0;
    virtual void on_gap(const std::string& channel) = 0;
    void subscribe(const std::string& channel, const std::string& extra_params);

    std::map<std::string, int64_t> sids_;  // channel -> sid
    std::map<int64_t, int64_t> seq_;       // sid -> last seq
    int next_id_ = 1;

private:
    simdjson::ondemand::parser parser_;
};

// Books, trades, and ticker for every KXBTCD market in the wanted set.
class KalshiMarkets : public KalshiFeed {
public:
    KalshiMarkets(Context& ctx, const Signer& s)
        : KalshiFeed(ctx, {"kalshi_markets", kKalshiWsHost, kKalshiWsPath, &s, 60}) {}
    void set_wanted(std::set<std::string> tickers);
    // Fresh book snapshots for all tracked markets.
    void snapshot_all(const std::string& why);

protected:
    void on_connect() override;
    void record(int64_t, std::string_view, std::string&&) override;
    void on_gap(const std::string&) override;

private:
    void sync();
    std::set<std::string> wanted_, subscribed_;
    int64_t last_gap_snapshot_ns_ = 0;
};

// Both BTC index channels, plus lifecycle messages for KXBTCD.
class KalshiReference : public KalshiFeed {
public:
    KalshiReference(Context& ctx, const Signer& s, std::function<void()> on_new_market)
        : KalshiFeed(ctx, {"kalshi_reference", kKalshiWsHost, kKalshiWsPath, &s, 15}),
          on_new_market_(std::move(on_new_market)) {}

protected:
    void on_connect() override;
    void record(int64_t, std::string_view, std::string&&) override;
    void on_gap(const std::string&) override {}

private:
    std::function<void()> on_new_market_;
};

// Polls REST for the market list and for book snapshots used to check the recorded books.
class KalshiDiscovery {
public:
    KalshiDiscovery(Context& ctx, KalshiMarkets& m) : ctx_(ctx), markets_(m), wake_(ctx.io) {}
    void start();
    void poll_soon();

private:
    asio::awaitable<void> poll_loop();
    asio::awaitable<void> check_loop();
    asio::awaitable<void> hourly_loop();
    // Adds tickers opening before `open_before` (0 = no limit). Returns false on failure.
    asio::awaitable<bool> fetch(std::string status, int64_t open_before, std::set<std::string>& out);

    Context& ctx_;
    KalshiMarkets& markets_;
    asio::steady_timer wake_;
    std::set<std::string> open_, known_;
    int64_t last_full_save_ns_ = 0;
};
