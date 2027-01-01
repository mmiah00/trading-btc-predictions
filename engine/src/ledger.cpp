#include "ledger.hpp"
#include "kalshi_json.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <simdjson.h>
#include <stdexcept>
#include <unistd.h>

namespace dom = simdjson::dom;

static std::string str(dom::element e, const char* k) {
    std::string_view v;
    return e[k].get_string().get(v) ? std::string() : std::string(v);
}
static int64_t num(dom::element e, const char* k) {
    int64_t v = 0;
    return e[k].get_int64().get(v) ? 0 : v;
}
static std::string head(const char* kind, int64_t ns) { return std::string("{\"ns\":") + std::to_string(ns) + ",\"k\":\"" + kind + "\""; }
static std::string f(const char* k, const std::string& v) { return std::string(",\"") + k + "\":" + json_quote(v); }
static std::string f(const char* k, int64_t v) { return std::string(",\"") + k + "\":" + std::to_string(v); }

Ledger::Ledger(const std::string& path) {
    {
        std::ifstream in(path);
        std::string line;
        dom::parser p;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            dom::element doc;
            // A line cut short by a crash was never acted on: each is flushed to disk before its action is taken.
            if (p.parse(line).get(doc)) { ++skipped_; continue; }
            apply(line);
            ++replayed_;
        }
    }
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd_ < 0) throw std::runtime_error("cannot open journal " + path + ": " + std::strerror(errno));
}

Ledger::~Ledger() {
    if (fd_ >= 0) ::close(fd_);
}

bool Ledger::record(const std::string& line) {
    std::string out = "\n" + line + "\n";   // the leading newline ends any line a crash cut short
    const char* p = out.data();
    size_t left = out.size();
    while (left) {
        ssize_t w = ::write(fd_, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::string("journal write failed: ") + std::strerror(errno));
        }
        p += w;
        left -= size_t(w);
    }
    if (::fdatasync(fd_) != 0) throw std::runtime_error(std::string("journal flush failed: ") + std::strerror(errno));
    return apply(line);
}

bool Ledger::apply(const std::string& line) {
    dom::parser p;
    dom::element e;
    if (p.parse(line).get(e)) throw std::runtime_error("journal line is not JSON: " + line);
    std::string k = str(e, "k");
    int64_t ns = num(e, "ns");
    if (k == "add") {
        Intent i;
        i.client_id = str(e, "cid"); i.ticker = str(e, "ticker"); i.event = str(e, "event"); i.reason = str(e, "reason");
        i.side = str(e, "side") == "no" ? Buy::No : Buy::Yes;
        i.price_e4 = num(e, "price"); i.count_e2 = num(e, "count"); i.rest = num(e, "rest") != 0; i.expire_s = num(e, "expire");
        return orders_.add(i, ns);
    }
    if (k == "sent") return orders_.sent(str(e, "cid"), ns);
    if (k == "unknown") return orders_.unknown(str(e, "cid"), ns);
    if (k == "created") return orders_.created(str(e, "cid"), str(e, "oid"), num(e, "fill"), num(e, "remaining"), ns);
    if (k == "rejected") return orders_.rejected(str(e, "cid"), str(e, "code"), ns);
    if (k == "missing") return orders_.missing(str(e, "cid"), ns);
    if (k == "cancel_sent") return orders_.cancel_sent(str(e, "cid"), ns);
    if (k == "status") return orders_.status(str(e, "oid"), str(e, "cid"), str(e, "st"), num(e, "fill"), num(e, "remaining"), num(e, "kms"), ns);
    if (k == "fill") return orders_.fill(str(e, "tid"), str(e, "oid"), str(e, "cid"), num(e, "count"), num(e, "fee"), ns);
    if (k == "settled") { orders_.settled(str(e, "event")); return true; }
    if (k == "cash") {
        cash_[num(e, "shard")] = {num(e, "ms"), num(e, "cash")};
        return true;
    }
    if (k == "basis") {
        if (basis_) return false;
        basis_ = num(e, "cents");
        return true;
    }
    if (k == "result") {
        const std::string event = str(e, "event");
        std::string strategy = str(e, "strategy");
        if (strategy.empty()) strategy = "e9m";   // written before there were two strategies
        if (has_result(results_, event, strategy)) return false;
        results_[event][strategy] = EventResult{num(e, "close"), num(e, "pnl"), str(e, "detail")};
        ++result_count_;
        return true;
    }
    throw std::runtime_error("journal line of unknown kind: " + line);
}

bool Ledger::add(const Intent& i, int64_t ns) {
    return record(head("add", ns) + f("cid", i.client_id) + f("ticker", i.ticker) + f("event", i.event) +
                  f("side", std::string(i.side == Buy::No ? "no" : "yes")) + f("price", i.price_e4) + f("count", i.count_e2) +
                  f("rest", int64_t(i.rest)) + f("expire", i.expire_s) + f("reason", i.reason) + "}");
}
bool Ledger::sent(const std::string& cid, int64_t ns) { return record(head("sent", ns) + f("cid", cid) + "}"); }
bool Ledger::unknown(const std::string& cid, int64_t ns) { return record(head("unknown", ns) + f("cid", cid) + "}"); }
bool Ledger::created(const std::string& cid, const std::string& oid, int64_t fill_e2, int64_t remaining_e2, int64_t ns) {
    return record(head("created", ns) + f("cid", cid) + f("oid", oid) + f("fill", fill_e2) + f("remaining", remaining_e2) + "}");
}
bool Ledger::rejected(const std::string& cid, const std::string& code, int64_t ns) {
    return record(head("rejected", ns) + f("cid", cid) + f("code", code) + "}");
}
bool Ledger::missing(const std::string& cid, int64_t ns) { return record(head("missing", ns) + f("cid", cid) + "}"); }
bool Ledger::cancel_sent(const std::string& cid, int64_t ns) { return record(head("cancel_sent", ns) + f("cid", cid) + "}"); }
bool Ledger::status(const std::string& oid, const std::string& cid, const std::string& st, int64_t fill_e2, int64_t remaining_e2,
                    int64_t kalshi_ms, int64_t ns) {
    return record(head("status", ns) + f("oid", oid) + f("cid", cid) + f("st", st) + f("fill", fill_e2) + f("remaining", remaining_e2) +
                  f("kms", kalshi_ms) + "}");
}
bool Ledger::fill(const std::string& tid, const std::string& oid, const std::string& cid, int64_t count_e2, int64_t fee_e4, int64_t ns) {
    return record(head("fill", ns) + f("tid", tid) + f("oid", oid) + f("cid", cid) + f("count", count_e2) + f("fee", fee_e4) + "}");
}
void Ledger::settled(const std::string& event, int64_t ns) { record(head("settled", ns) + f("event", event) + "}"); }
void Ledger::cash(int64_t shard, int64_t ms, int64_t cash_e6, const std::string& why, int64_t ns) {
    record(head("cash", ns) + f("shard", shard) + f("ms", ms) + f("cash", cash_e6) + f("why", why) + "}");
}
std::optional<std::pair<int64_t, int64_t>> Ledger::cash_base(int64_t shard) const {
    const auto it = cash_.find(shard);
    if (it == cash_.end()) return std::nullopt;
    return it->second;
}
bool Ledger::basis(int64_t cents, const std::string& why, int64_t ns) {
    if (basis_) return false;
    return record(head("basis", ns) + f("cents", cents) + f("why", why) + "}");
}
bool Ledger::result(const std::string& event, const std::string& strategy, const EventResult& r, int64_t ns) {
    if (has_result(results_, event, strategy)) return false;
    return record(head("result", ns) + f("event", event) + f("strategy", strategy) + f("close", r.close_s) + f("pnl", r.pnl_e6) +
                  f("detail", r.detail) + "}");
}
