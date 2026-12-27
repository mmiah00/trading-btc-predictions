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
test_that("a planted release burst is measured from earlier releases only, and widens forecasts across it", {
  m3 <- fake(days = 150, seed = 4); n <- nrow(m3)
  dates <- seq(as.Date("2023-01-11"), by = "7 days", length.out = 20)      # Wednesdays, 8:30 New York time
  rel <- data.frame(release = "cpi", date = format(dates), time_et = "08:30", status = "released")
  rel$time <- as.numeric(as.POSIXct(paste(rel$date, rel$time_et), tz = "America/New_York"))
  boost <- rep(c(20, 5), c(5, 10))                                         # 20 times the variance, then 5 times
  for (t in rel$time) { i <- match(t, m3$start) + 0:14; m3$true[i] <- m3$true[i] * boost }
  set.seed(5); m3$price <- 50000 * exp(cumsum(rnorm(n, 0, sqrt(m3$true))))
  d3 <- checkpoints(m3, hours_of(m3), o); b <- vol_basics(m3, d3, o); rw <- release_windows(b, rel, o)
  expect_equal(fit_jump(rw, rel$time[5], o)$cpi, rep(1, 15))               # fewer than 6 earlier releases: no change
  j <- fit_jump(rw, max(rel$time) + 3600, o)$cpi
  expect_equal(mean(j[1:5]), 20, tolerance = .35); expect_equal(mean(j[6:15]), 5, tolerance = .35)
  expect_equal(fit_jump(rw, rel$time[12] + 60, o)$cpi, fit_jump(rw, rel$time[11] + 900, o)$cpi)   # a release counts only once its window is over
  mult <- release_multiplier(rw, list(cpi = j), n, o); i <- match(rel$time[3], m3$start)
  expect_equal(mult[i + 0:14], j); expect_equal(mult[c(i - 1, i + 15)], c(1, 1))
  from <- as.numeric(as.POSIXct("2023-04-01", tz = "UTC")); slot <- season_slot(rel$time[1])
  expect_lt(vol_season(b, from, o, skip = rw$minutes)$var[slot], vol_season(b, from, o)$var[slot] / 1.5)   # left out of the pattern
  f0 <- forecast_all(m3, d3, o); f1 <- forecast_all(m3, d3, o, releases = rel, j_inputs = TRUE)
  r <- match(rel$time, m3$start); across <- sapply(seq_len(nrow(f0)), function(k) any(r > f0$now[k] & r <= f0$end[k]))
  truth <- remaining(cums(m3$true), f0); te <- !is.na(f0$har_volume) & !is.na(f1$har_volume)
  q <- function(f, k) mean(qlike(truth[k], f$har_volume[k]))
  expect_gt(sum(te & across), 10); expect_lt(q(f1, te & across), q(f0, te & across) / 2)
  expect_lt(q(f1, te & !across), q(f0, te & !across) * 1.1)               # little change elsewhere
  # w_season_v2: release windows only left out of the pattern. Ordinary weekdays at 8:30 were too wide before.
  f2 <- forecast_all(m3, d3, o, releases = rel, jump = FALSE); te2 <- te & !is.na(f2$har_volume)
  zone <- release_clock(m3$start, rel, o); cz <- cumsum(zone); ordinary <- cz[f0$end] - cz[f0$now] > 0
  ny <- as.POSIXlt(as.POSIXct(m3$start[zone], origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")
  expect_true(all(ny$wday %in% 1:5) && !any(format(ny, "%Y-%m-%d") %in% rel$date) && all(ny$hour * 60 + ny$min >= 505 & ny$hour * 60 + ny$min < 530))
  expect_equal(sum(zone) / 25, sum(format(seq(as.Date(min(ny)), as.Date(max(ny)), 1), "%u") <= "5") - sum(rel$date >= format(min(ny)) & rel$date <= format(max(ny))))
  expect_gt(sum(te2 & ordinary), 10); expect_lt(q(f2, te2 & ordinary), q(f0, te2 & ordinary))
  expect_false(any(ordinary & across))
})
cat("ok\n")
