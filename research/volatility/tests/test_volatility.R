# Rscript research/volatility/tests/test_volatility.R
library(testthat); source("research/volatility/functions.R")
o <- modifyList(vol_settings, list(train_months = 3))
hours_of <- function(m) { h <- m$start[m$start %% 3600 == 3540] + 60; tibble(close = h, estimate = m$price[match(h - 60, m$start)], value = NA_real_) }
# Made-up prices: a daily pattern in volume and variance, plus slow changes in level.
fake <- function(days = 150, seed = 1, link = TRUE) {
  set.seed(seed); start <- as.numeric(as.POSIXct("2023-01-01", tz = "UTC")) + 60 * (0:(days * 1440 - 1)); n <- length(start)
  slot <- season_slot(start); pat <- exp(sin(2 * pi * slot / 288)); lev <- exp(as.numeric(stats::filter(rnorm(n, 0, .02), .9995, "recursive")))
  v <- 1e-7 * lev * pat
  tibble(start, price = 50000 * exp(cumsum(rnorm(n, 0, sqrt(v)))), cb_volume = (if (link) v * 1e7 else pat) * rexp(n), bs_volume = 0, true = v)
}

test_that("window sums and the final minute's weight are right", {
  cs <- cums(c(1, 2, 3, NA, rep(1, 16)))
  expect_equal(window_sum(cs, 3, 3), 6); expect_true(is.na(window_sum(cs, 2, 3))); expect_true(is.na(window_sum(cs, 5, 3)))
  expect_equal(remaining(cums(rep(1, 20)), data.frame(end = 20, left = 5)), 4 + 1 / 3)
})
test_that("time slots follow New York through clock changes", {
  at <- function(x) season_slot(as.numeric(as.POSIXct(x, tz = "UTC")))
  expect_equal(at("2024-01-10 13:30"), at("2024-07-10 12:30")); expect_equal(at("2024-01-10 13:30"), 8.5 * 12 + 1)
  expect_equal(at("2024-01-13 05:00"), 289); expect_equal(at("2024-01-14 05:00"), 577)
})
m <- fake(); d <- checkpoints(m, hours_of(m), o); f <- forecast_all(m, d, o)
test_that("forecasts use only the past", {
  cut <- as.numeric(as.POSIXct("2023-05-10 06:00", tz = "UTC"))
  m2 <- m; late <- m2$start >= cut; m2$price[late] <- m2$price[late] * exp(cumsum(rnorm(sum(late), 0, .01))); m2$cb_volume[late] <- 50
  f2 <- forecast_all(m2, checkpoints(m2, hours_of(m2), o), o)
  k <- f$close - 60 * f$left <= cut; expect_gt(sum(k & !is.na(f$har)), 500)
  for (v in models) expect_equal(f[[v]][k], f2[[v]][k], info = v)
  expect_false(isTRUE(all.equal(f$har[!k], f2$har[!k])))
})
test_that("forecasts recover known variance, and the calendar helps when there is a pattern", {
  cs <- cums(m$true); truth <- remaining(cs, f); te <- !is.na(f$har_season)
  q <- sapply(models, function(v) mean(qlike(truth[te], f[[v]][te]), na.rm = TRUE)); print(round(q, 4))
  expect_lt(q["har_season"], q["har"]); expect_lt(q["har_season"], .05)
  for (v in models[-1]) expect_equal(mean(f$actual[te] / f[[v]][te], na.rm = TRUE), 1, tolerance = .1, info = v)
})
test_that("scores behave", {
  expect_equal(qlike(2, 2), 0); expect_gt(qlike(2, 1), 0)
  set.seed(1); s <- 50000 * exp(sqrt(3 / 5) * .01 * rt(1e5, 5))
  sc <- sapply(c(.5, 1, 2), function(k) mean(log_score(s, 50000, k * 1e-4, 5))); expect_equal(which.max(sc), 2)
})
cat("ok\n")
