// Decodes recorder files (.jsonl.zst) into data frames. Called from convert.R.
// Kalshi prices become integers in 1/10,000 dollar and sizes integers in 1/100 contract,
// so no Kalshi value ever passes through floating-point parsing.
#include <Rcpp.h>
#include <array>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <simdjson.h>
#include <unordered_map>
#include <zstd.h>
namespace od = simdjson::ondemand;
using sv = std::string_view;

// ---- Columns ----

constexpr int64_t kNaI64 = INT64_MIN;  // bit64's NA

struct Col {
    virtual ~Col() = default;
    virtual SEXP done() = 0;
};
struct I64 : Col {
    std::vector<int64_t> v;
    void add(int64_t x) { v.push_back(x); }
    SEXP done() override {
        Rcpp::NumericVector o(v.size());
        if (!v.empty()) std::memcpy(&o[0], v.data(), v.size() * 8);
        o.attr("class") = "integer64";
        return o;
    }
};
struct Dbl : Col {
    std::vector<double> v;
    void add(double x) { v.push_back(x); }
    SEXP done() override { return Rcpp::wrap(v); }
};
struct Str : Col {  // stored as a factor, which Parquet writes as a dictionary
    std::vector<int> v;
    std::deque<std::string> levels;  // stable addresses for the string_view keys
    std::unordered_map<sv, int> index;
    void add(sv s) {
        auto it = index.find(s);
        if (it == index.end()) {
            levels.emplace_back(s);
            it = index.emplace(sv(levels.back()), int(levels.size())).first;
        }
        v.push_back(it->second);
    }
    void na() { v.push_back(NA_INTEGER); }
    SEXP done() override {
        Rcpp::IntegerVector o(v.begin(), v.end());
        Rcpp::CharacterVector l(levels.size());
        for (size_t i = 0; i < levels.size(); ++i) l[i] = Rf_mkCharLenCE(levels[i].data(), int(levels[i].size()), CE_UTF8);
        o.attr("levels") = l;
        o.attr("class") = "factor";
        return o;
    }
};

struct Table {
    std::vector<std::pair<std::string, std::unique_ptr<Col>>> cols;
    template <class T> T& col(const char* name) {
        cols.emplace_back(name, std::make_unique<T>());
        return static_cast<T&>(*cols.back().second);
    }
    Rcpp::List done() {
        Rcpp::List l(cols.size());
        Rcpp::CharacterVector n(cols.size());
        R_xlen_t rows = 0;
        for (size_t i = 0; i < cols.size(); ++i) {
            l[i] = cols[i].second->done();
            n[i] = cols[i].first;
            rows = Rf_xlength(l[i]);
        }
        l.attr("names") = n;
        l.attr("row.names") = Rcpp::IntegerVector::create(NA_INTEGER, -int(rows));
        l.attr("class") = "data.frame";
        return l;
    }
};

// ---- Parsing ----

// Decimal string to integer with `dec` decimal places. Fails rather than rounds.
static int64_t fixed(sv s, int dec) {
    bool neg = !s.empty() && s[0] == '-';
    size_t i = neg;
    if (i == s.size()) throw std::runtime_error("empty number");
    int64_t v = 0;
    int seen = -1;
    for (; i < s.size(); ++i) {
        char c = s[i];
        if (c == '.' && seen < 0) { seen = 0; continue; }
        if (c < '0' || c > '9') throw std::runtime_error("bad number: " + std::string(s));
        if (seen >= dec) {
            if (c != '0') throw std::runtime_error("too many decimals: " + std::string(s));
            continue;
        }
        v = v * 10 + (c - '0');
        if (seen >= 0) ++seen;
    }
    for (int d = std::max(seen, 0); d < dec; ++d) v *= 10;
    return neg ? -v : v;
}
static int64_t price4(sv s) { return fixed(s, 4); }
static int64_t size2(sv s) { return fixed(s, 2); }

static double to_double(sv s) {
    char b[64];
    if (s.empty() || s.size() >= sizeof b) throw std::runtime_error("bad number: " + std::string(s));
    std::memcpy(b, s.data(), s.size());
    b[s.size()] = 0;
    char* end;
    double d = std::strtod(b, &end);
    if (*end) throw std::runtime_error("bad number: " + std::string(s));
    return d;
}

static int64_t to_i64(sv s) { return fixed(s, 0); }

// "2026-12-26T03:04:15.508997Z" to nanoseconds since 1970.
static int64_t iso_ns(sv s) {
    tm t{};
    if (s.size() < 20 || s.back() != 'Z' || !strptime(std::string(s.substr(0, 19)).c_str(), "%Y-%m-%dT%H:%M:%S", &t))
        throw std::runtime_error("bad time: " + std::string(s));
    int64_t ns = 0;
    int digits = 0;
    for (size_t i = 20; i + 1 < s.size(); ++i, ++digits) ns = ns * 10 + (s[i] - '0');
    for (; digits < 9; ++digits) ns *= 10;
    return int64_t(timegm(&t)) * 1'000'000'000 + ns;
}

// Optional string field: "" if missing or null.
template <class O> static sv opt_str(O&& o, const char* key) {
    sv s;
    return o[key].get(s) ? sv() : s;
}
template <class O> static int64_t opt_i64(O&& o, const char* key) {
    int64_t v;
    return o[key].get(v) ? kNaI64 : v;
}

struct Meta { int64_t recv; int64_t conn; };
using Handler = std::function<void(const Meta&, od::object&)>;

// Runs `fn` on every line. Returns {lines, bad lines, truncated}.
struct ReadStats { double lines = 0, bad = 0; bool truncated = false; std::string first_error; };
static ReadStats read_file(const std::string& path, const Handler& fn) {
    ReadStats st;
    std::unique_ptr<FILE, int (*)(FILE*)> f(std::fopen(path.c_str(), "rb"), std::fclose);
    if (!f) Rcpp::stop("cannot open " + path);
    std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> z(ZSTD_createDCtx(), ZSTD_freeDCtx);
    std::vector<char> in(ZSTD_DStreamInSize()), out(ZSTD_DStreamOutSize());
    od::parser parser;
    std::string line;
    size_t pending = 0;  // non-zero while inside a compressed frame
    auto handle = [&] {
        ++st.lines;
        line.reserve(line.size() + simdjson::SIMDJSON_PADDING);
        try {
            auto doc = parser.iterate(line.data(), line.size(), line.capacity());
            Meta m{doc["r"], doc["c"]};
            od::object d = doc["d"];
            fn(m, d);
        } catch (const std::exception& e) {
            if (!st.bad++) st.first_error = std::string(e.what()) + " in: " + line.substr(0, 300);
        }
        line.clear();
    };
    while (size_t n = std::fread(in.data(), 1, in.size(), f.get())) {
        Rcpp::checkUserInterrupt();
        ZSTD_inBuffer ib{in.data(), n, 0};
        for (;;) {
            ZSTD_outBuffer ob{out.data(), out.size(), 0};
            pending = ZSTD_decompressStream(z.get(), &ob, &ib);
            if (ZSTD_isError(pending)) Rcpp::stop("damaged file " + path + ": " + ZSTD_getErrorName(pending));
            const char *p = out.data(), *end = p + ob.pos;
            while (p < end) {
                auto* nl = static_cast<const char*>(std::memchr(p, '\n', end - p));
                line.append(p, nl ? nl : end);
                if (!nl) break;
                handle();
                p = nl + 1;
            }
            if (ib.pos == ib.size && ob.pos < ob.size) break;
        }
    }
    st.truncated = pending != 0 || !line.empty();
    return st;
}

static Rcpp::List result(Rcpp::List tables, const ReadStats& s) {
    return Rcpp::List::create(Rcpp::_["tables"] = tables, Rcpp::_["lines"] = s.lines, Rcpp::_["bad"] = s.bad,
                              Rcpp::_["truncated"] = s.truncated, Rcpp::_["first_error"] = s.first_error);
}

// Every message is parsed in full before any row is added, so a bad message never
// leaves columns with different lengths.

// ---- Kalshi ----

static Rcpp::List kalshi_book(const std::string& path) {
    Table t;
    auto &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn"), &seq = t.col<I64>("seq");
    auto &kind = t.col<Str>("kind"), &ticker = t.col<Str>("ticker");
    auto &clock = t.col<I64>("clock"), &ts = t.col<I64>("ts_ms");
    auto& side = t.col<Str>("side");
    auto &price = t.col<I64>("price_e4"), &size = t.col<I64>("size_e2");
    struct Level { bool yes; int64_t p, q; };
    std::vector<Level> lv;
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        std::string type{sv(d["type"])};
        int64_t sq = d["seq"];
        od::object b = d["msg"];
        std::string tk{sv(b["market_ticker"])};
        int64_t ck = b["clock"], tms = kNaI64;
        lv.clear();
        bool snap = type == "orderbook_snapshot";
        if (snap) {
            for (bool yes : {true, false}) {
                od::array a;
                if (b[yes ? "yes_dollars_fp" : "no_dollars_fp"].get(a)) continue;
                for (od::array x : a) {
                    auto it = x.begin();
                    int64_t p = price4(sv(*it));
                    int64_t q = size2(sv(*++it));
                    lv.push_back({yes, p, q});
                }
            }
        } else if (type == "orderbook_delta") {
            int64_t p = price4(sv(b["price_dollars"])), q = size2(sv(b["delta_fp"]));
            sv sd = b["side"];
            lv.push_back({sd == "yes", p, q});
            tms = opt_i64(b, "ts_ms");
        } else throw std::runtime_error("unexpected type " + type);
        auto row = [&] {
            recv.add(m.recv); conn.add(m.conn); seq.add(sq);
            kind.add(snap ? "snapshot" : "delta"); ticker.add(tk); clock.add(ck); ts.add(tms);
        };
        for (auto& l : lv) { row(); side.add(l.yes ? "yes" : "no"); price.add(l.p); size.add(l.q); }
        // An empty snapshot still means "the book is now empty", so it keeps one row.
        if (lv.empty()) { row(); side.na(); price.add(kNaI64); size.add(kNaI64); }
    });
    return result(Rcpp::List::create(Rcpp::_["kalshi_book"] = t.done()), s);
}

static Rcpp::List kalshi_trade(const std::string& path) {
    Table t;
    auto &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn"), &seq = t.col<I64>("seq");
    auto &id = t.col<Str>("trade_id"), &ticker = t.col<Str>("ticker");
    auto &ts = t.col<I64>("ts_ms"), &price = t.col<I64>("yes_price_e4"), &size = t.col<I64>("size_e2");
    auto& taker = t.col<Str>("taker_side");
    auto& block = t.col<I64>("is_block");
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        int64_t sq = d["seq"];
        od::object b = d["msg"];
        std::string i{sv(b["trade_id"])}, tk{sv(b["market_ticker"])};
        int64_t p = price4(sv(b["yes_price_dollars"])), q = size2(sv(b["count_fp"]));
        std::string sd{opt_str(b, "taker_side")};
        bool bl = false;
        if (b["is_block_trade"].get(bl)) bl = false;
        int64_t tm = b["ts_ms"];
        recv.add(m.recv); conn.add(m.conn); seq.add(sq); id.add(i); ticker.add(tk); ts.add(tm);
        price.add(p); size.add(q); block.add(bl);
        if (sd.empty()) taker.na(); else taker.add(sd);
    });
    return result(Rcpp::List::create(Rcpp::_["kalshi_trade"] = t.done()), s);
}

static Rcpp::List kalshi_ticker(const std::string& path) {
    Table t;
    auto &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn");
    auto& ticker = t.col<Str>("ticker");
    auto& ts = t.col<I64>("ts_ms");
    static const char* names[] = {"last_price_e4", "yes_bid_e4", "yes_ask_e4", "yes_bid_size_e2", "yes_ask_size_e2",
                                  "volume_e2", "open_interest_e2", "last_trade_size_e2"};
    static const char* keys[] = {"price_dollars", "yes_bid_dollars", "yes_ask_dollars", "yes_bid_size_fp", "yes_ask_size_fp",
                                 "volume_fp", "open_interest_fp", "last_trade_size_fp"};
    std::vector<I64*> c;
    for (auto* n : names) c.push_back(&t.col<I64>(n));
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        od::object b = d["msg"];
        std::string tk{sv(b["market_ticker"])};
        int64_t v[8], tm = b["ts_ms"];
        for (int i = 0; i < 8; ++i) {
            sv x = opt_str(b, keys[i]);
            v[i] = x.empty() ? kNaI64 : i < 3 ? price4(x) : size2(x);
        }
        recv.add(m.recv); conn.add(m.conn); ticker.add(tk); ts.add(tm);
        for (int i = 0; i < 8; ++i) c[i]->add(v[i]);
    });
    return result(Rcpp::List::create(Rcpp::_["kalshi_ticker"] = t.done()), s);
}

// Both index channels. `window_avg` is the running average of the settlement window,
// present only in the final minute before each quarter hour.
static Rcpp::List kalshi_index(const std::string& path, bool fast) {
    Table t;
    auto &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn"), &seq = t.col<I64>("seq");
    auto &src = t.col<I64>("source_ts_ms"), &relay = t.col<I64>("kalshi_received_ms");
    auto& value = t.col<Dbl>("value");
    Dbl *avg = nullptr, *win = nullptr;
    I64 *avg_n = nullptr, *win_n = nullptr, *win_end = nullptr;
    if (!fast) {
        avg = &t.col<Dbl>("avg_60s"); avg_n = &t.col<I64>("avg_60s_n");
        win = &t.col<Dbl>("window_avg"); win_n = &t.col<I64>("window_n"); win_end = &t.col<I64>("window_end_ms");
    }
    od::parser inner;
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        int64_t sq = d["seq"];
        od::object b = d["msg"];
        if (sv(b["index_id"]) != "BRTI") throw std::runtime_error("unexpected index");
        int64_t rl = b["received_at"], st;
        double v, a = NA_REAL, w = NA_REAL;
        int64_t an = kNaI64, wn = kNaI64, we = kNaI64;
        if (fast) {
            v = to_double(sv(b["value_usd"]));
            st = b["source_ts_ms"];
        } else {
            simdjson::padded_string raw{sv(b["data"])};
            auto u = inner.iterate(raw);
            st = u["time"];
            v = to_double(sv(u["value"]));
            od::object o;
            if (!b["avg_60s_data"].get(o)) { a = to_double(sv(o["value"])); an = o["window_size"]; }
            if (!b["last_60s_windowed_average_15min"].get(o)) {
                w = to_double(sv(o["value"])); wn = o["window_size"]; we = o["window_end_ts_exclusive"];
            }
        }
        recv.add(m.recv); conn.add(m.conn); seq.add(sq); src.add(st); relay.add(rl); value.add(v);
        if (!fast) { avg->add(a); avg_n->add(an); win->add(w); win_n->add(wn); win_end->add(we); }
    });
    const char* name = fast ? "kalshi_index_5hz" : "kalshi_index";
    return result(Rcpp::List::create(Rcpp::_[name] = t.done()), s);
}

static Rcpp::List kalshi_lifecycle(const std::string& path) {
    Table t;
    auto& recv = t.col<I64>("recv_ns");
    auto &type = t.col<Str>("type"), &ev = t.col<Str>("event_type"), &ticker = t.col<Str>("ticker"), &res = t.col<Str>("result");
    auto& settle = t.col<I64>("settlement_value_e4");
    auto &open = t.col<I64>("open_ts"), &close = t.col<I64>("close_ts"), &det = t.col<I64>("determination_ts"), &sts = t.col<I64>("settled_ts");
    auto& raw = t.col<Str>("raw");
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        std::string js{sv(d.raw_json())};
        d.reset();
        std::string ty{sv(d["type"])};
        od::object b = d["msg"];
        std::string e{opt_str(b, "event_type")}, tk{opt_str(b, "market_ticker")}, r{opt_str(b, "result")};
        if (tk.empty()) tk = std::string(opt_str(b, "event_ticker"));
        sv x = opt_str(b, "settlement_value");
        int64_t sval = x.empty() ? kNaI64 : price4(x);
        int64_t o = opt_i64(b, "open_ts"), c = opt_i64(b, "close_ts"), dt = opt_i64(b, "determination_ts"), st = opt_i64(b, "settled_ts");
        recv.add(m.recv); type.add(ty);
        if (e.empty()) ev.na(); else ev.add(e);
        if (tk.empty()) ticker.na(); else ticker.add(tk);
        if (r.empty()) res.na(); else res.add(r);
        settle.add(sval); open.add(o); close.add(c); det.add(dt); sts.add(st); raw.add(js);
    });
    return result(Rcpp::List::create(Rcpp::_["kalshi_lifecycle"] = t.done()), s);
}

// One row per market, the first time it appears in the file or when its status changes.
static Rcpp::List kalshi_market(const std::string& path) {
    Table t;
    auto& recv = t.col<I64>("recv_ns");
    auto &ticker = t.col<Str>("ticker"), &event = t.col<Str>("event_ticker"), &status = t.col<Str>("status"), &stype = t.col<Str>("strike_type");
    auto& strike = t.col<Dbl>("floor_strike");
    auto &open = t.col<I64>("open_ts"), &close = t.col<I64>("close_ts");
    auto& levels = t.col<Str>("price_level_structure");
    std::map<std::string, std::string> last;
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        for (od::object k : d["markets"]) {
            std::string tk{sv(k["ticker"])}, ev{sv(k["event_ticker"])}, st{sv(k["status"])}, ty{sv(k["strike_type"])};
            double f;
            if (k["floor_strike"].get(f)) f = NA_REAL;
            int64_t o = iso_ns(sv(k["open_time"])) / 1'000'000'000, c = iso_ns(sv(k["close_time"])) / 1'000'000'000;
            std::string pl{opt_str(k, "price_level_structure")};
            auto& prev = last[tk];
            if (prev == st) continue;
            prev = st;
            recv.add(m.recv); ticker.add(tk); event.add(ev); status.add(st); stype.add(ty); strike.add(f);
            open.add(o); close.add(c);
            if (pl.empty()) levels.na(); else levels.add(pl);
        }
    });
    return result(Rcpp::List::create(Rcpp::_["kalshi_market"] = t.done()), s);
}

static Rcpp::List recorder_event(const std::string& path) {
    Table t;
    auto &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn");
    auto &kind = t.col<Str>("kind"), &feed = t.col<Str>("feed"), &detail = t.col<Str>("detail");
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        std::string k{sv(d["kind"])}, f{sv(d["feed"])}, x{sv(d["detail"].raw_json())};
        recv.add(m.recv); conn.add(m.conn); kind.add(k); feed.add(f); detail.add(x);
    });
    return result(Rcpp::List::create(Rcpp::_["recorder_event"] = t.done()), s);
}

// ---- Exchanges: one shared layout for trades and one for best bid and ask ----

struct Trades {
    Table t;
    I64 &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn");
    Str &ex = t.col<Str>("exchange"), &id = t.col<Str>("trade_id");
    I64& ts = t.col<I64>("exchange_ns");
    Dbl &price = t.col<Dbl>("price"), &size = t.col<Dbl>("size");
    Str& side = t.col<Str>("taker_side");
    I64& replay = t.col<I64>("is_replay");
    // `sd`: 'b' buy, 's' sell, 0 unknown. `old`: sent on connecting, so recv_ns is not when it happened.
    void add(const Meta& m, const char* e, sv i, int64_t tn, double p, double q, char sd, bool old = false) {
        recv.add(m.recv); conn.add(m.conn); ex.add(e); id.add(i); ts.add(tn); price.add(p); size.add(q);
        if (sd) side.add(sd == 'b' ? "buy" : "sell"); else side.na();
        replay.add(old);
    }
};
struct Quotes {
    Table t;
    I64 &recv = t.col<I64>("recv_ns"), &conn = t.col<I64>("conn");
    Str& ex = t.col<Str>("exchange");
    I64& ts = t.col<I64>("exchange_ns");
    Dbl &bid = t.col<Dbl>("bid"), &bq = t.col<Dbl>("bid_size"), &ask = t.col<Dbl>("ask"), &aq = t.col<Dbl>("ask_size");
    void add(const Meta& m, const char* e, int64_t tn, double b, double bs, double a, double as) {
        recv.add(m.recv); conn.add(m.conn); ex.add(e); ts.add(tn); bid.add(b); bq.add(bs); ask.add(a); aq.add(as);
    }
};
static std::pair<double, double> best_of(od::array a) {
    for (od::array x : a) {
        auto it = x.begin();
        double p = to_double(sv(*it));
        return {p, to_double(sv(*++it))};
    }
    return {NA_REAL, NA_REAL};
}

static Rcpp::List exchange_trades(const std::string& path, const std::string& stream) {
    Trades o;
    std::map<int64_t, bool> seen;  // connections that already sent their opening batch
    struct Row { std::string id; int64_t ts; double p, q; char sd; };
    std::vector<Row> rows;
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        rows.clear();
        bool old = false;
        const char* ex;
        if (stream == "coinbase_trade") {
            ex = "coinbase";
            old = sv(d["type"]) == "last_match";
            int64_t id = d["trade_id"];
            // Coinbase reports the resting order's side, so the taker is the opposite.
            char sd = sv(d["side"]) == "sell" ? 'b' : 's';
            double q = to_double(sv(d["size"])), p = to_double(sv(d["price"]));
            rows.push_back({std::to_string(id), iso_ns(sv(d["time"])), p, q, sd});
        } else if (stream == "kraken_trade") {
            ex = "kraken";
            old = sv(d["type"]) == "snapshot";
            for (od::object x : d["data"]) {
                char sd = sv(x["side"]) == "buy" ? 'b' : 's';
                double p = x["price"], q = x["qty"];
                int64_t id = x["trade_id"];
                rows.push_back({std::to_string(id), iso_ns(sv(x["timestamp"])), p, q, sd});
            }
        } else if (stream == "bitstamp_trade") {
            ex = "bitstamp";
            od::object x = d["data"];
            int64_t id = x["id"];
            double q = to_double(sv(x["amount_str"])), p = to_double(sv(x["price_str"]));
            int64_t ty = x["type"];
            rows.push_back({std::to_string(id), to_i64(sv(x["microtimestamp"])) * 1000, p, q, ty == 0 ? 'b' : 's'});
        } else if (stream == "gemini_trade") {
            ex = "gemini";
            int64_t e = d["E"], id = d["t"];
            double p = to_double(sv(d["p"])), q = to_double(sv(d["q"]));
            bool buyer_rested = d["m"];
            rows.push_back({std::to_string(id), e, p, q, buyer_rested ? 's' : 'b'});
        } else if (stream == "cryptocom_trade") {
            ex = "cryptocom";
            old = int64_t(d["id"]) != -1;  // the reply to our subscription carries recent trades
            for (od::object x : d["result"]["data"]) {
                std::string id{sv(x["d"])};
                int64_t t = x["t"];
                double p = to_double(sv(x["p"])), q = to_double(sv(x["q"]));
                rows.push_back({id, t * 1'000'000, p, q, sv(x["s"]) == "BUY" ? 'b' : 's'});
            }
        } else if (stream == "bullish_trade") {
            ex = "bullish";
            old = sv(d["type"]) == "snapshot";
            for (od::object x : d["data"]["trades"]) {
                std::string id{sv(x["tradeId"])};
                double p = to_double(sv(x["price"])), q = to_double(sv(x["quantity"]));
                bool buy = sv(x["side"]) == "BUY", taker = x["isTaker"];
                rows.push_back({id, to_i64(sv(x["createdAtTimestamp"])) * 1'000'000, p, q, buy == taker ? 'b' : 's'});
            }
        } else if (stream == "lmax_ticker") {
            ex = "lmax";
            std::string id{opt_str(d, "trade_id")};
            if (id.empty()) return;
            int64_t t = iso_ns(sv(d["timestamp"]));
            double q = to_double(sv(d["last_quantity"])), p = to_double(sv(d["last_price"]));
            old = !seen[m.conn];
            rows.push_back({id, t, p, q, 0});
        } else throw std::runtime_error("unknown stream");
        seen[m.conn] = true;
        for (auto& r : rows) o.add(m, ex, r.id, r.ts, r.p, r.q, r.sd, old);
    });
    return result(Rcpp::List::create(Rcpp::_["trade"] = o.t.done()), s);
}

static Rcpp::List exchange_quotes(const std::string& path, const std::string& stream) {
    Quotes o;
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        int64_t ts;
        std::array<double, 4> v;
        const char* ex;
        auto book = [&](od::array a, int i) { auto [p, q] = best_of(a); v[i] = p; v[i + 1] = q; };
        if (stream == "kraken_bbo") {
            ex = "kraken";
            od::object x = d["data"].at(0);
            v = {x["bid"], x["bid_qty"], x["ask"], x["ask_qty"]};
            ts = iso_ns(sv(x["timestamp"]));
        } else if (stream == "gemini_bbo") {
            ex = "gemini";
            ts = d["E"];
            v = {to_double(sv(d["b"])), to_double(sv(d["B"])), to_double(sv(d["a"])), to_double(sv(d["A"]))};
        } else if (stream == "bullish_bbo") {
            ex = "bullish";
            od::object x = d["data"];
            for (int i : {0, 2}) {  // one flat [price, size] pair per side
                v[i] = v[i + 1] = NA_REAL;
                int k = i;
                for (sv y : x[i ? "ask" : "bid"]) if (k < i + 2) v[k++] = to_double(y);
            }
            ts = to_i64(sv(x["timestamp"])) * 1'000'000;
        } else if (stream == "bitstamp_book") {
            ex = "bitstamp";
            od::object x = d["data"];
            ts = to_i64(sv(x["microtimestamp"])) * 1000;
            book(x["bids"], 0);
            book(x["asks"], 2);
        } else if (stream == "cryptocom_book") {
            ex = "cryptocom";
            od::object x = d["result"]["data"].at(0);
            book(x["asks"], 2);
            book(x["bids"], 0);
            ts = int64_t(x["t"]) * 1'000'000;
        } else if (stream == "lmax_book") {
            ex = "lmax";
            ts = iso_ns(sv(d["timestamp"]));
            for (int i : {0, 2}) {
                v[i] = v[i + 1] = NA_REAL;
                for (od::object x : d[i ? "asks" : "bids"]) {
                    v[i] = to_double(sv(x["price"]));
                    v[i + 1] = to_double(sv(x["quantity"]));
                    break;
                }
            }
        } else throw std::runtime_error("unknown stream");
        o.add(m, ex, ts, v[0], v[1], v[2], v[3]);
    });
    return result(Rcpp::List::create(Rcpp::_["quote"] = o.t.done()), s);
}

// Coinbase sends a full book on connecting and then only changes, so the book carries
// over from file to file through `state`. Emits a row when the best bid or ask changes.
static Rcpp::List coinbase_quotes(const std::string& path, Rcpp::Nullable<Rcpp::List> state) {
    Quotes o;
    std::map<double, double> bids, asks;
    int64_t conn = 0;
    double unusable = 0;
    if (state.isNotNull()) {
        Rcpp::List st(state);
        conn = std::stoll(Rcpp::as<std::string>(st["conn"]));
        for (int i : {0, 1}) {
            Rcpp::NumericVector p = st[i ? "ask_price" : "bid_price"], q = st[i ? "ask_size" : "bid_size"];
            for (R_xlen_t k = 0; k < p.size(); ++k) (i ? asks : bids)[p[k]] = q[k];
        }
    }
    std::array<double, 4> last{};
    auto s = read_file(path, [&](const Meta& m, od::object& d) {
        bool snap = sv(d["type"]) == "snapshot";
        if (snap) {
            std::map<double, double> nb, na;
            for (int i : {1, 0})
                for (od::array x : d[i ? "asks" : "bids"]) {
                    auto it = x.begin();
                    double p = to_double(sv(*it));
                    (i ? na : nb)[p] = to_double(sv(*++it));
                }
            bids.swap(nb);
            asks.swap(na);
            conn = m.conn;
        } else {
            if (m.conn != conn) { ++unusable; return; }  // change without its starting book
            for (od::array x : d["changes"]) {
                auto it = x.begin();
                bool buy = sv(*it) == "buy";
                double p = to_double(sv(*++it));
                double q = to_double(sv(*++it));
                auto& b = buy ? bids : asks;
                if (q == 0) b.erase(p); else b[p] = q;
            }
        }
        int64_t ts = iso_ns(sv(d["time"]));
        if (bids.empty() || asks.empty()) return;
        std::array<double, 4> v{bids.rbegin()->first, bids.rbegin()->second, asks.begin()->first, asks.begin()->second};
        if (!snap && v == last) return;
        last = v;
        o.add(m, "coinbase", ts, v[0], v[1], v[2], v[3]);
    });
    std::vector<double> bp, bq, ap, aq;
    for (auto& [p, q] : bids) { bp.push_back(p); bq.push_back(q); }
    for (auto& [p, q] : asks) { ap.push_back(p); aq.push_back(q); }
    Rcpp::List r = result(Rcpp::List::create(Rcpp::_["quote"] = o.t.done()), s);
    r["unusable"] = unusable;
    r["state"] = Rcpp::List::create(Rcpp::_["conn"] = std::to_string(conn), Rcpp::_["bid_price"] = bp, Rcpp::_["bid_size"] = bq,
                                    Rcpp::_["ask_price"] = ap, Rcpp::_["ask_size"] = aq);
    return r;
}

// [[Rcpp::export]]
Rcpp::List decode_file(std::string path, std::string stream, Rcpp::Nullable<Rcpp::List> state = R_NilValue) {
    if (stream == "kalshi_book") return kalshi_book(path);
    if (stream == "kalshi_trade") return kalshi_trade(path);
    if (stream == "kalshi_ticker") return kalshi_ticker(path);
    if (stream == "kalshi_index") return kalshi_index(path, false);
    if (stream == "kalshi_index_5hz") return kalshi_index(path, true);
    if (stream == "kalshi_lifecycle") return kalshi_lifecycle(path);
    if (stream == "kalshi_market_list") return kalshi_market(path);
    if (stream == "recorder_events") return recorder_event(path);
    if (stream == "coinbase_book") return coinbase_quotes(path, state);
    if (stream == "lmax_ticker" || (stream.size() > 6 && stream.substr(stream.size() - 6) == "_trade")) return exchange_trades(path, stream);
    return exchange_quotes(path, stream);
}


#include <Rcpp.h>
#ifdef RCPP_USE_GLOBAL_ROSTREAM
Rcpp::Rostream<true>&  Rcpp::Rcout = Rcpp::Rcpp_cout_get();
Rcpp::Rostream<false>& Rcpp::Rcerr = Rcpp::Rcpp_cerr_get();
#endif

// decode_file
Rcpp::List decode_file(std::string path, std::string stream, Rcpp::Nullable<Rcpp::List> state);
RcppExport SEXP sourceCpp_1_decode_file(SEXP pathSEXP, SEXP streamSEXP, SEXP stateSEXP) {
BEGIN_RCPP
    Rcpp::RObject rcpp_result_gen;
    Rcpp::RNGScope rcpp_rngScope_gen;
    Rcpp::traits::input_parameter< std::string >::type path(pathSEXP);
    Rcpp::traits::input_parameter< std::string >::type stream(streamSEXP);
    Rcpp::traits::input_parameter< Rcpp::Nullable<Rcpp::List> >::type state(stateSEXP);
    rcpp_result_gen = Rcpp::wrap(decode_file(path, stream, state));
    return rcpp_result_gen;
END_RCPP
}
