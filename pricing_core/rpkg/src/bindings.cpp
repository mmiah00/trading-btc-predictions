#include <Rcpp.h>
#include <pricing_core/ewma.hpp>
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
