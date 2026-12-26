// Replays recorded Kalshi order books and returns every change of the best bid and ask.
// Rows must be sorted by market, then arrival. Follows the rules in recorder/README.md.
#include <Rcpp.h>
#include <map>

// kind: 1 snapshot, 0 delta. side: 1 yes, 0 no, NA for an empty snapshot.
// broken: sorted times after which every book is unusable until its next snapshot.
// [[Rcpp::export]]
Rcpp::DataFrame top_of_book(Rcpp::IntegerVector market, Rcpp::NumericVector t, Rcpp::IntegerVector conn,
                            Rcpp::NumericVector seq, Rcpp::IntegerVector kind, Rcpp::NumericVector clock,
                            Rcpp::IntegerVector side, Rcpp::IntegerVector price_e4, Rcpp::NumericVector size_e2,
                            Rcpp::NumericVector broken) {
    std::vector<int> om;
    std::vector<double> ot, obid, obs, oask, oas;
    std::map<int, double> yes, no;  // price -> size
    bool valid = false;
    int cur_conn = NA_INTEGER;
    double snap_clock = 0;
    R_xlen_t nb = broken.size(), b = 0, n = t.size();
    double last[4];
    bool have_last = false;

    auto emit = [&](int m, double when) {
        double v[4] = {NA_REAL, NA_REAL, NA_REAL, NA_REAL};
        if (valid && !yes.empty()) { v[0] = yes.rbegin()->first / 1e4; v[1] = yes.rbegin()->second / 100; }
        if (valid && !no.empty()) { v[2] = (10000 - no.rbegin()->first) / 1e4; v[3] = no.rbegin()->second / 100; }
        bool same = have_last;
        for (int k = 0; k < 4 && same; ++k) same = v[k] == last[k] || (ISNAN(v[k]) && ISNAN(last[k]));
        if (same) return;
        std::copy(v, v + 4, last);
        have_last = true;
        om.push_back(m); ot.push_back(when);
        obid.push_back(v[0]); obs.push_back(v[1]); oask.push_back(v[2]); oas.push_back(v[3]);
    };

    for (R_xlen_t i = 0; i < n;) {
        if (i == 0 || market[i] != market[i - 1]) {
            yes.clear(); no.clear();
            valid = have_last = false;
            b = 0;
        }
        while (b < nb && broken[b] <= t[i]) {
            if (valid) { valid = false; emit(market[i], broken[b]); }
            ++b;
        }
        // One message can span several rows. Apply all of it before looking at the best prices.
        R_xlen_t j = i;
        while (j < n && market[j] == market[i] && t[j] == t[i] && seq[j] == seq[i] && conn[j] == conn[i]) ++j;
        if (kind[i] == 1) {
            yes.clear(); no.clear();
            valid = true;
            cur_conn = conn[i];
            snap_clock = clock[i];
            for (R_xlen_t k = i; k < j; ++k)
                if (side[k] != NA_INTEGER) (side[k] ? yes : no)[price_e4[k]] = size_e2[k];
        } else if (valid && conn[i] != cur_conn) {
            valid = false;
        } else if (valid && clock[i] > snap_clock) {
            for (R_xlen_t k = i; k < j; ++k) {
                auto& s = side[k] ? yes : no;
                double& q = s[price_e4[k]];
                q += size_e2[k];
                if (q <= 0) s.erase(price_e4[k]);
            }
        }
        emit(market[i], t[i]);
        // Breaks after a market's last message.
        if (j == n || market[j] != market[i])
            for (; b < nb; ++b)
                if (valid) { valid = false; emit(market[i], broken[b]); }
        i = j;
        if (i % 1000000 < 2) Rcpp::checkUserInterrupt();
    }
    return Rcpp::DataFrame::create(Rcpp::_["market"] = om, Rcpp::_["t"] = ot, Rcpp::_["bid"] = obid,
                                   Rcpp::_["bid_size"] = obs, Rcpp::_["ask"] = oask, Rcpp::_["ask_size"] = oas);
}
