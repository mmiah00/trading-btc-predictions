#include <Rcpp.h>
#include <pricing_core/ewma.hpp>
#include <pricing_core/market_fit.hpp>
#include <pricing_core/pricing.hpp>
using namespace Rcpp;

static double at(const NumericVector& x, R_xlen_t i) { return x[x.size() == 1 ? 0 : i]; }

// Rows are independent moments. `var` has one row per moment, or a single row for all;
// its columns are minutes before the close.
// [[Rcpp::export]]
DataFrame settlement_dist_cpp(NumericVector spot, NumericVector tau, NumericMatrix var, NumericVector sum_obs,
                              NumericVector n_obs, NumericVector rel_err2, int prints, int last_print_offset) {
    R_xlen_t n = 0;
    bool empty = false;
    for (R_xlen_t k : {spot.size(), tau.size(), R_xlen_t(var.nrow()), sum_obs.size(), n_obs.size(), rel_err2.size()}) {
        n = std::max(n, k);
        empty |= k == 0;
    }
    if (empty) n = 0;
    for (R_xlen_t k : {spot.size(), tau.size(), R_xlen_t(var.nrow()), sum_obs.size(), n_obs.size(), rel_err2.size()})
        if (!empty && k != 1 && k != n) stop("inputs must have length 1 or the same length");
    pricing::Window w{prints, last_print_offset};
    NumericVector mean(n, NA_REAL), sd(n, NA_REAL);
    IntegerVector left(n, NA_INTEGER);
    std::vector<double> curve(var.ncol());
    for (R_xlen_t i = 0; i < n; ++i) {
        const double s = at(spot, i), t = at(tau, i), so = at(sum_obs, i), no = at(n_obs, i), e = at(rel_err2, i);
        bool missing = ISNAN(s) || ISNAN(t) || ISNAN(so) || ISNAN(no) || ISNAN(e);
        for (int j = 0; j < var.ncol(); ++j) {
            curve[j] = var(var.nrow() == 1 ? 0 : i, j);
            missing |= ISNAN(curve[j]);
        }
        if (missing) continue;  // a missing input gives a missing answer
        if (no != std::floor(no)) stop("n_obs must be a whole number");
        try {
            auto r = pricing::settlement(s, t, {curve.data(), curve.size()}, so, int(no), e, w);
            mean[i] = r.mean; sd[i] = r.sd; left[i] = r.prints_left;
        } catch (const std::invalid_argument& err) {
            stop("row %d: %s", int(i + 1), err.what());
        }
    }
    return DataFrame::create(_["mean"] = mean, _["sd"] = sd, _["prints_left"] = left);
}

// [[Rcpp::export]]
NumericVector prob_above_cpp(NumericVector mean, NumericVector sd, NumericVector strike, NumericVector nu) {
    R_xlen_t n = std::max({mean.size(), sd.size(), strike.size(), nu.size()});
    for (R_xlen_t k : {mean.size(), sd.size(), strike.size(), nu.size()}) {
        if (k == 0) return NumericVector(0);
        if (k != 1 && k != n) stop("inputs must have length 1 or the same length");
    }
    NumericVector p(n, NA_REAL);
    for (R_xlen_t i = 0; i < n; ++i) {
        const double m = at(mean, i), s = at(sd, i), k = at(strike, i), v = at(nu, i);
        if (ISNAN(m) || ISNAN(s) || ISNAN(k) || ISNAN(v)) continue;
        if (s < 0) stop("sd must be zero or more");
        p[i] = pricing::prob_above({m, s, 0}, k, v);
    }
    return p;
}

// [[Rcpp::export]]
NumericVector shape_cdf_cpp(NumericVector z, double nu) {
    NumericVector p(z.size());
    for (R_xlen_t i = 0; i < z.size(); ++i) p[i] = pricing::shape_cdf(z[i], nu);
    return p;
}

// [[Rcpp::export]]
NumericVector ewma_variance_cpp(NumericVector time, NumericVector price, double half_life, double max_gap, double min_weight) {
    if (time.size() != price.size()) stop("time and price must have the same length");
    pricing::EwmaVariance e(half_life, max_gap, min_weight);
    NumericVector v(time.size());
    for (R_xlen_t i = 0; i < time.size(); ++i) {
        e.update(time[i], price[i]);
        v[i] = e.ready() ? e.variance() : NA_REAL;
    }
    return v;
}

// Fits one ladder per run of equal ids.
// [[Rcpp::export]]
DataFrame fit_ladders_cpp(NumericVector id, NumericVector strike, NumericVector bid, NumericVector ask, NumericVector fixed_sd,
                          double nu, bool fit_nu, double mid_pull, double huber) {
    const R_xlen_t n = id.size();
    if (strike.size() != n || bid.size() != n || ask.size() != n) stop("id, strike, bid, and ask must have the same length");
    std::vector<R_xlen_t> from;
    for (R_xlen_t i = 0; i < n; ++i) if (i == 0 || id[i] != id[i - 1]) from.push_back(i);
    const R_xlen_t g = from.size();
    from.push_back(n);
    if (fixed_sd.size() != 1 && fixed_sd.size() != g) stop("sd must have length 1 or one value per ladder");
    NumericVector oid(g), mean(g), sd(g), onu(g), cost(g), max_miss(g);
    LogicalVector ok(g), crossed(g);
    IntegerVector strikes(g), two(g), outside(g);
    pricing::FitOptions o;
    o.nu = nu; o.fit_nu = fit_nu; o.mid_pull = mid_pull; o.huber = huber;
    std::vector<double> b, a;
    for (R_xlen_t j = 0; j < g; ++j) {
        if (j % 256 == 0) checkUserInterrupt();
        const R_xlen_t s = from[j], m = from[j + 1] - s;
        b.assign(bid.begin() + s, bid.begin() + s + m);
        a.assign(ask.begin() + s, ask.begin() + s + m);
        for (auto& x : b) if (ISNAN(x)) x = 0;  // no bid
        for (auto& x : a) if (ISNAN(x)) x = 1;  // no ask
        const double fs = at(fixed_sd, j);
        o.fixed_sd = ISNAN(fs) ? 0 : fs;
        pricing::MarketFit r;
        try {
            r = pricing::fit_market(&strike[s], b.data(), a.data(), std::size_t(m), o);
        } catch (const std::invalid_argument& e) {
            stop("ladder %d: %s", int(j + 1), e.what());
        }
        oid[j] = id[s]; ok[j] = r.ok; crossed[j] = r.crossed; strikes[j] = r.strikes; two[j] = r.two_sided;
        mean[j] = r.ok ? r.mean : NA_REAL; sd[j] = r.ok ? r.sd : NA_REAL; onu[j] = r.ok ? r.nu : NA_REAL;
        cost[j] = r.ok ? r.cost : NA_REAL; max_miss[j] = r.ok ? r.max_miss : NA_REAL; outside[j] = r.ok ? r.outside : NA_INTEGER;
    }
    return DataFrame::create(_["id"] = oid, _["ok"] = ok, _["mean"] = mean, _["sd"] = sd, _["nu"] = onu, _["crossed"] = crossed,
                             _["strikes"] = strikes, _["two_sided"] = two, _["outside"] = outside, _["max_miss"] = max_miss, _["cost"] = cost);
}

// [[Rcpp::export]]
NumericVector implied_variance_cpp(NumericVector sd, NumericVector spot, NumericVector tau, double rel_err2, int prints, int last_print_offset) {
    const R_xlen_t n = std::max({sd.size(), spot.size(), tau.size()});
    for (R_xlen_t k : {sd.size(), spot.size(), tau.size()}) if (k != 1 && k != n) stop("inputs must have length 1 or the same length");
    NumericVector v(n, NA_REAL);
    for (R_xlen_t i = 0; i < n; ++i) {
        const double s = at(sd, i), p = at(spot, i), t = at(tau, i);
        if (ISNAN(s) || ISNAN(p) || ISNAN(t)) continue;
        const double x = pricing::implied_variance(s, p, t, rel_err2, {prints, last_print_offset});
        v[i] = ISNAN(x) ? NA_REAL : x;
    }
    return v;
}
