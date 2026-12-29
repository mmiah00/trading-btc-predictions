# Rscript research/backtest/tests/test_backtest.R     (no internet needed)
library(testthat); source("research/backtest/functions.R")
t0 <- day_ts("2026-03-02 15:00")   # a Monday, 10:00 in New York

test_that("release hours are the hour before a close that contains a release", {
  rel <- data.frame(time = t0 - 1800)                         # 9:30 New York
  expect_equal(in_release_hour(t0 + 3600 * (-1:2), rel), c(FALSE, TRUE, FALSE, FALSE))
  expect_true(in_release_hour(t0, data.frame(time = t0 - 3600)))     # at the start of the hour: inside
  expect_false(in_release_hour(t0, data.frame(time = t0)))           # at the close: the next hour's
})

# One event at each decision time with five strikes; the model is sure BTC ends near 50,000, Kalshi is not.
ladder <- function(close = t0, won = c(1, 1, 1, 0, 0), left = 30, w = 1) {
  k <- c(49500, 49750, 50000, 50250, 50500)
  tibble(event = paste0("E", close), close, left, strike = k, won, z = c(2, 1, 0, -1, -2), w,
         bid = c(.90, .60, .40, .20, .05), ask = c(.92, .62, .42, .22, .07), bid_next = c(.90, .60, .40, .20, .05), ask_next = c(.92, .62, .42, .22, .07),
         p_model = c(.99, .95, .50, .03, .01))
}

test_that("paper trading's rule buys one strike per event and time, away from Kalshi's center, and pays the fee", {
  d <- bind_rows(ladder(), ladder(left = 15))
  t <- paper_rule(d, releases = data.frame(time = 0))
  expect_equal(nrow(t), 2); expect_true(all(abs(t$z) >= 0.5))
  expect_equal(t$cost, ifelse(t$side == "YES", t$ask, 1 - t$bid) + fee(ifelse(t$side == "YES", t$ask, 1 - t$bid)))
  expect_equal(t$profit, t$won_trade - t$cost)
  expect_equal(t$won_trade, ifelse(t$side == "YES", t$won, 1 - t$won))
})

test_that("no trade in a release hour, at a 5-minute decision, or without a trust weight", {
  expect_equal(nrow(paper_rule(ladder(), releases = data.frame(time = t0 - 600))), 0)
  expect_equal(nrow(paper_rule(ladder(left = 5), releases = data.frame(time = 0))), 0)
  expect_equal(nrow(paper_rule(ladder(w = NA), releases = data.frame(time = 0))), 0)
})

test_that("trust 0 follows Kalshi, so nothing beats its price", {
  expect_equal(nrow(paper_rule(ladder(w = 0), releases = data.frame(time = 0))), 0)
})

test_that("a minute late, the trade is kept only if the new price is still worth it", {
  d <- ladder(); t <- paper_rule(d, releases = data.frame(time = 0)); s <- t$strike
  d2 <- d; d2$ask_next[d2$strike == s] <- 0.99; d2$bid_next[d2$strike == s] <- 0.01
  late <- paper_rule(d2, releases = data.frame(time = 0))
  expect_equal(late$profit, t$profit); expect_true(is.na(late$late_profit))
  expect_equal(t$late_profit, t$profit)                                  # the same quote a minute later
})

test_that("the summary's hit rate, break-even and profit agree with the trades", {
  t <- tibble(event = rep(c("a", "b", "c", "d"), each = 2), won_trade = c(1, 1, 0, 0, 1, 0, 1, 1), cost = rep(c(.6, .3), 4), p_win = .7,
              profit = won_trade - cost, contracts = 1, late_profit = c(NA, .1, NA, NA, NA, NA, NA, NA))
  s <- trade_summary(t)
  expect_equal(s$trades, 8); expect_equal(s$wins, 5L); expect_equal(s$hit_rate, 5 / 8); expect_equal(s$breakeven, .45)
  expect_equal(s$cents, 100 * mean(t$profit)); expect_equal(s$dollars, sum(t$profit)); expect_equal(s$late_cents, 10)
  expect_true(s$cents_low <= s$cents && s$cents <= s$cents_high)
  expect_equal(trade_summary(t[0, ])$trades, 0L)
})

test_that("the largest fall is measured from the running peak", {
  expect_equal(max_drawdown(c(1, 1, -3, 1, 2)), 3); expect_equal(max_drawdown(c(-1, -1)), 2); expect_equal(max_drawdown(c(1, 2)), 0)
})

test_that("reliability finds a calibrated forecast calibrated, and a bold one bold", {
  set.seed(1); n <- 40000; p <- runif(n); event <- rep(seq_len(n / 4), each = 4)
  r <- reliability(p, as.numeric(runif(n) < p), event)
  expect_lt(max(abs(r$happened - r$said)), 0.03); expect_equal(sum(r$prices), n)
  bold <- reliability(plogis(2 * qlogis(p)), as.numeric(runif(n) < p), event)
  expect_gt(bold$happened[1], bold$said[1]); expect_lt(tail(bold$happened, 1), tail(bold$said, 1))
})

test_that("Brier and log loss favor the better forecast, and the comparison is against the first column", {
  set.seed(2); n <- 20000; truth <- runif(n); won <- as.numeric(runif(n) < truth)
  d <- tibble(event = rep(seq_len(n / 5), each = 5), won, sharp = truth, vague = 0.5 + 0.5 * (truth - 0.5))
  x <- compare_probs(d, c("sharp", "vague"))
  expect_equal(x$brier_vs_first[1], 0); expect_gt(x$brier_vs_first[2], 0); expect_gt(x$low[2], 0)
  expect_lt(x$log_loss[1], x$log_loss[2]); expect_equal(x$brier[1], mean((truth - won)^2))
})

test_that("the encompassing test finds half the model's information as w near 0.5, and a noise model as w near 0", {
  set.seed(4); n <- 20000; mid <- runif(n, .05, .95); model <- plogis(qlogis(mid) + rnorm(n, 0, .8))
  sim <- function(w) tibble(event = rep(seq_len(n / 10), each = 10), bid = mid - .005, ask = mid + .005, p_model = model,
                            won = rbinom(n, 1, plogis(qlogis(mid) + w * (qlogis(model) - qlogis(mid)))))
  half <- encompassing(sim(.5), draws = 50); none <- encompassing(sim(0), draws = 50)
  expect_equal(half$rows, n); expect_equal(half$events, n / 10)
  expect_lt(half$regression_low, .5); expect_gt(half$regression_high, .5); expect_gt(half$regression_low, .3)
  expect_gt(half$trust, .2); expect_gt(half$trust_low, 0)
  expect_lt(none$regression_low, 0); expect_gt(none$regression_high, 0); expect_lt(none$trust, .1)
  expect_true(all(c(half$regression_low <= half$regression, half$regression <= half$regression_high)))
})

test_that("virtual strikes are $250 apart, within reach, and scored against the settlement", {
  f <- tibble(close = t0 + 3600 * 1:2, left = 30, spot = c(50000, 50100), settle = c(50300, 49000), var = (400 / 50000)^2, nu = c(5, 3))
  v <- virtual_strikes(f)
  expect_true(all(v$strike %% 250 == 0)); expect_true(all(abs(v$z) <= test_settings$reach))
  expect_equal(range(v$strike[v$close == f$close[1]]), c(49500, 50500))
  expect_equal(v$won, as.numeric(f$settle[match(v$close, f$close)] > v$strike))
  one <- v[v$close == f$close[1], ]; expect_true(all(diff(one$p) < 0))
  expect_equal(one$p, shape_cdf((50000 - one$strike) / 400, 5))
})

test_that("candles parse from both of Kalshi's tiers, with empty sides as NA", {
  regular <- '{"candlesticks":[{"end_period_ts":100,"volume_fp":"12.50","yes_ask":{"close_dollars":"0.7600"},"yes_bid":{"close_dollars":"0.0000"}}]}'
  historical <- '{"candlesticks":[{"end_period_ts":100,"volume":12.5,"yes_ask":{"close":1},"yes_bid":{"close":0.75}}]}'
  expect_equal(parse_candles(regular), tibble(end = 100, bid = NA_real_, ask = 0.76, volume = 12.5))
  expect_equal(parse_candles(historical), tibble(end = 100, bid = 0.75, ask = NA_real_, volume = 12.5))
  expect_null(parse_candles('{"candlesticks":[]}'))
  no_bids <- '{"candlesticks":[{"end_period_ts":100,"volume_fp":"0","yes_ask":{"close_dollars":"0.0300"},"yes_bid":{}}]}'
  expect_equal(parse_candles(no_bids)$bid, NA_real_)
})

test_that("the center offset comes from the 90 days before each month, and repricing follows it", {
  close <- day_ts("2026-01-01") + 3600 * seq_len(24 * 150)
  gap <- ifelse(close < day_ts("2026-03-01"), 2, 6)                  # the index runs $2, then $6, above the exchanges
  hours <- tibble(close, official = TRUE, estimate = 50000, value = 50000 + gap)
  o <- center_offset(day_ts(c("2026-03-10", "2026-04-10", "2026-06-10")), hours)
  expect_equal(o[1], 2); expect_true(o[2] > 2 && o[2] < 6); expect_equal(o[3], 6)
  d <- tibble(spot = 50000, strike = c(49800, 50000, 50200), var = (200 / 50000)^2, nu = 5)
  r <- recenter(d, 10)
  expect_equal(r$spot, rep(50010, 3)); expect_true(all(r$p_model > recenter(d, 0)$p_model))
  expect_equal(recenter(d, 0)$p_model, shape_cdf((50000 - d$strike) / 200, 5))
})

test_that("each month's trust weight comes from earlier months only", {
  set.seed(3); months <- day_ts(sprintf("2026-%02d-10", 2:7))
  d <- bind_rows(lapply(months, function(m) tibble(close = m + 3600 * rep(1:200, each = 2), left = 30, z = 1, bid = .4, ask = .42,
                                                       p_model = runif(400), won = as.numeric(runif(400) < .41))))
  w <- walk_trust(d, first = 3)
  expect_true(all(is.na(w$w[month_of(w$close) < "2026-05"]))); expect_true(all(is.finite(w$w[month_of(w$close) >= "2026-05"])))
  d2 <- d; late <- month_of(d$close) == "2026-07"; d2$won[late] <- 1 - d2$won[late]
  w2 <- walk_trust(d2, first = 3); expect_equal(w2$w[!late], w$w[!late])
})
