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
