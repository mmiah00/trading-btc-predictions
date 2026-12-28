# Rscript research/model/tests/test_model.R     (no internet needed)
library(testthat); source("research/model/functions.R")
fake <- function(days = 60, seed = 1) {
  set.seed(seed); n <- days * 1440; start <- as.numeric(as.POSIXct("2024-01-01", tz = "UTC")) + 60 * (0:(n - 1))
  p <- 50000 * exp(cumsum(rnorm(n, 0, 3e-4 * exp(.5 * sin(2 * pi * season_slot(start) / 288)))))
  tibble(start, coinbase = p, bitstamp = p * exp(rnorm(n, 0, 5e-5)), price = p, cb_volume = rexp(n) + .01, bs_volume = rexp(n) + .01)
}
hours_of <- function(m) { h <- m$start[m$start %% 3600 == 3540] + 60; tibble(close = h, estimate = m$price[match(h - 60, m$start)], value = NA_real_) }
m <- fake(); d <- checkpoints(m, hours_of(m)); d$var <- 9e-8 * d$left

test_that("direction inputs never use the future", {
  x <- direction_inputs(m, d); cut <- 40 * 1440 + 17; m2 <- m; j <- (cut + 1):nrow(m)
  for (v in c("coinbase", "bitstamp", "price")) m2[[v]][j] <- m[[v]][j] * runif(length(j), .9, 1.1); m2$cb_volume[j] <- 99
  y <- direction_inputs(m2, d); past <- d$now <= cut; expect_equal(x[past, ], y[past, ]); expect_false(isTRUE(all.equal(x[!past, ], y[!past, ])))
})
test_that("a real direction signal is found, and noise is not", {
  set.seed(3); n <- 24000; close <- as.numeric(as.POSIXct("2022-01-01", tz = "UTC")) + 3600 * seq_len(n)
  x <- cbind(a = rnorm(n), b = rnorm(n)); z <- rt(n, 5) * sqrt(.6)
  g <- function(k) { e <- tibble(close, left = 60, spot = 50000, var = 1e-5, settle = 50000 * exp((k * x[, "a"] + z) * sqrt(1e-5))); s <- walk_direction(x, e); mean((shifted_score(e, s) - shifted_score(e, 0))[!is.na(s)]) }
  expect_gt(g(.15), .005); expect_lt(g(0), .0005)
})
test_that("the live forecast equals the tested one", {
  b <- vol_basics(m, d); season <- vol_season(b, max(m$start) + 60); x <- vol_features(b, season); model <- list(season = season, vol = vol_fit(x, b$d, seq_len(nrow(d))))
  for (h in c(60, 15)) { i <- which(d$left == h & d$now > 45 * 1440)[1]
    expect_equal(live_variance(model, m[seq_len(d$now[i]), ], d$close[i]), vol_apply(model$vol, x, b$d, i)$har_volume, tolerance = 1e-9) }
  i <- which(d$left == 60 & d$now > 45 * 1440)[1]; v <- sapply(c(0, 15, 30), function(s) live_variance(model, m[seq_len(d$now[i] + s), ], d$close[i])); expect_true(all(diff(v) < 0))
  expect_error(live_variance(model, m[seq_len(d$now[i] + 57), ], d$close[i]), "covers")
})
test_that("decisions follow the prediction, but only at a good price", {
  k <- seq(49000, 51000, 100); q <- function(c) { p <- floor(100 * shape_cdf((c - k) / 200, 5)) / 100; list(b = ifelse(p <= 0, NA, p), a = pmin(p + .01, .99)) }
  h <- q(50150); r <- decide(k, h$b, h$a, 50000, 200); expect_equal(sum(r$buy), 1); expect_equal(r$side[r$buy], "NO")      # we expect lower than Kalshi does
  h <- q(49850); r <- decide(k, h$b, h$a, 50000, 200); expect_equal(r$side[r$buy], "YES")
  h <- q(50000); r <- decide(k, h$b, h$a, 50000, 200); expect_equal(sum(r$buy), 0)                                        # price already agrees
  r <- decide(50000, .25, .27, 49950, 200); expect_false(r$buy && r$side == "NO")                                          # likely below, but NO costs too much
  h <- q(50150); expect_equal(sum(decide(k, h$b, h$a, 50000, 200, trust = 0)$buy), 0)
})

test_that("strikes near Kalshi's center are skipped, and the trade moves elsewhere or stops", {
  k <- seq(49000, 51000, 100); q <- function(c) { p <- floor(100 * shape_cdf((c - k) / 200, 5)) / 100; list(b = ifelse(p <= 0, NA, p), a = pmin(p + .01, .99)) }
  h <- q(50150); z <- (50150 - k) / 200; free <- decide(k, h$b, h$a, 50000, 200)
  kept <- decide(k, h$b, h$a, 50000, 200, allowed = tradeable(z))
  expect_true(abs(z[free$buy]) < .5)                                              # left alone, the best trade is near the money
  expect_true(!any(kept$buy) || all(abs(z[kept$buy]) >= .5))                      # skipped, it is either elsewhere or nothing
  expect_equal(sum(decide(k, h$b, h$a, 50000, 200, allowed = FALSE)$buy), 0)      # nothing allowed: no trade, e.g. when the fit fails
  expect_equal(tradeable(c(-1, -.49, .49, .5, NA)), c(TRUE, FALSE, FALSE, TRUE, FALSE))
  r <- decide(k, h$b, h$a, 50000, 200, trust = .4); expect_equal(r$p, r$mid + .4 * (r$model_yes - r$mid))
})

test_that("trades are sized for the account, and the fee is Kalshi's", {
  expect_equal(fee(.5, 1), .0175); expect_equal(fee(.5, 100), .0175); expect_equal(fee(.1, 1), .0063)   # rounded up to $0.0001
  expect_equal(fee(.01, 1), .0007); expect_equal(fee(.82, 1), .0104)                          # as the demo charged; $0.010332 rounds up
  expect_equal(size_trade(.6, .537, 25), 1); expect_equal(size_trade(.15, .106, 25), 1); expect_equal(size_trade(.5, .5, 25), 0)   # at $25: one
  expect_equal(size_trade(.99, .95, .9), 0)                                                    # $0.036 at risk allowed: not even one
  big <- list(bankroll = 10000, fixed = NULL, kelly = .25, event_cap = .04)                   # sizing by Kelly, for a larger account
  expect_equal(size_trade(.6, .537, 10000, big), round(10000 * .25 * (.6 - .537) / (1 - .537) / .537))   # about $340 at 54 cents
  expect_equal(size_trade(.6, .537, 25, big), 1)       # 1.6 contracts by Kelly, but $1 at most on one event
  expect_equal(size_trade(.15, .106, 25, big), 3)      # 2.9 contracts at about 11 cents
  expect_equal(size_trade(.11, .106, 25, big), 0)      # too small an edge for one contract
  expect_equal(size_trade(.5, .5, 25, big), 0)
  k <- seq(49000, 51000, 100); p <- floor(100 * shape_cdf((50150 - k) / 200, 5)) / 100
  r <- decide(k, ifelse(p <= 0, NA, p), pmin(p + .01, .99), 50000, 200)
  b <- r[r$buy, ]; expect_equal(b$contracts, 1); expect_true(b$cost <= 25 * .04 + 1e-9)
  expect_true(all(r$contracts[!r$buy] == 0))
  expect_equal(sum(decide(k, ifelse(p <= 0, NA, p), pmin(p + .01, .99), 50000, 200, o = modifyList(model_settings, list(bankroll = .5)))$buy), 0)  # too little money for one
})

test_that("the trust fit finds a known weight", {
  set.seed(2); n <- 40000; mid <- runif(n, .1, .9); model <- plogis(qlogis(mid) + rnorm(n, 0, .6))
  truth <- mid + .4 * (model - mid); won <- as.numeric(runif(n) < truth)   # the true chance is 40% of the way to the model
  expect_equal(fit_trust(won, model, mid - .005, mid + .005), .4, tolerance = .05)
  won <- as.numeric(runif(n) < mid)                                        # now the mid is right and the model is noise
  expect_lt(fit_trust(won, model, mid - .005, mid + .005), .05)
})
cat("ok\n")
test_that("the width correction finds a known error and leaves a right width alone", {
  set.seed(5); n <- 6000; close <- as.numeric(as.POSIXct("2024-01-01 01:00", tz = "UTC")) + 3600 * seq_len(n); v <- 1e-5
  wk <- day_type(close) == "weekend"; true_sd <- ifelse(wk, .8, 1) * sqrt(v)
  d <- tibble(close, left = 30, spot = 50000, var = v, settle = 50000 * exp(rt(n, 4) * sqrt(2 / 4) * true_sd))
  cal <- fit_calibration(d, types = c("weekday", "weekend")); expect_equal(cal$scale[cal$type == "weekday"], 1, tolerance = .04); expect_equal(cal$scale[cal$type == "weekend"], .8, tolerance = .05)
  expect_equal(cal$nu[cal$type == "weekday"], 4, tolerance = .8)
  w <- fit_calibration(d); expect_equal(w$scale[w$type == "weekday"], 1); expect_equal(w$nu[w$type == "weekday"], 5)   # weekdays are left alone
  # The hour that closes at midnight belongs to Sunday; the one closing at 1am, to Monday.
  expect_equal(day_type(as.numeric(as.POSIXct(c("2026-12-26 12:00", "2026-12-28 00:00", "2026-12-28 01:00"), tz = "America/New_York"))), c("weekend", "weekend", "weekday"))
  c <- calibration_for(data.frame(left = c(15, 30), type = "weekday", scale = c(.9, 1.1), nu = c(4, 6)), c(15, 30, 20, 90), rep(as.numeric(as.POSIXct("2026-12-29 12:00", tz = "UTC")), 4))
  expect_equal(c[, "scale"], c(.9, 1.1, exp(log(.9) + log(20 / 15) / log(2) * log(1.1 / .9)), 1.1)); expect_equal(inside_expected(1e6), pnorm(1) - pnorm(-1), tolerance = 1e-4)
})
