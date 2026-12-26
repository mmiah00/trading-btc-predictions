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
cat("ok\n")
