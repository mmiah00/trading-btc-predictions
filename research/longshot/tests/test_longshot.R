# Rscript research/longshot/tests/test_longshot.R
suppressMessages(library(testthat)); source("research/longshot/functions.R")
close <- 1790002800

test_that("the fee is Kalshi's: 7% of p(1 - p), rounded up to $0.0001 on each order", {
  expect_equal(fee(.80), .0112); expect_equal(fee(.90), .0063); expect_equal(fee(.97), .0021); expect_equal(fee(.50), .0175)
  expect_equal(fee(.99), .0007)   # the demo charged $0.0007 for one contract at 1 cent, the same fee as at 99 cents
  expect_equal(fee(.80, 100), .0112)
})

test_that("quotes are the last candle at most 3 minutes old at each checkpoint, and a minute later", {
  c1 <- tibble(event = "E", close = close, ticker = "E-T1", strike = 100, won = 0,
               end = close - 60 * c(33, 31, 30, 29, 16, 15, 14), bid = c(.01, .02, .10, .12, .20, .21, .22), ask = c(.03, .04, .12, .14, .22, .23, .24))
  q <- longshot_quotes(c1)
  expect_equal(q$bid[q$left == 30], .10); expect_equal(q$bid_next[q$left == 30], .12)
  expect_equal(q$bid[q$left == 15], .21); expect_equal(q$bid_next[q$left == 15], .22)
  stale <- c1[c1$end <= close - 60 * 34 | c1$end == close - 60 * 33, ]           # nothing within 3 minutes of either checkpoint
  expect_equal(nrow(longshot_quotes(stale)), 0)
})

test_that("only strikes with a YES mid from 2 to 35 cents and both sides quoted qualify, and profit is right", {
  q <- tibble(event = "E", close = close, ticker = paste0("T", 1:6), strike = 1:6, won = c(0, 1, 0, 0, 0, 0), left = 30,
              bid = c(.18, .18, NA, .34, .005, .40), ask = c(.20, .20, .05, .36, .02, .42), bid_next = c(.19, NA, NA, .35, NA, NA), ask_next = .5)
  t <- longshot_trades(q)
  expect_equal(t$ticker, c("T1", "T2", "T4"))                                     # T3 no bid, T5 mid 1.25c, T6 mid 41c
  expect_equal(t$cost[1], .82 + .0104); expect_equal(t$profit[1], 1 - .8304); expect_equal(t$profit[2], -.8304)   # fee $0.010332, rounded up
  expect_equal(t$profit_next[1], 1 - (.81 + .0108)); expect_true(is.na(t$profit_next[2]))
  expect_equal(as.character(t$band), c("10-20c", "10-20c", "20-35c"))
})

test_that("intervals resample days, and the verdict follows the registered rule", {
  set.seed(2); n <- 4000; day <- sprintf("2026-%02d-%02d", rep(2:11, each = 400), rep(1:20, 200))
  good <- tibble(day = day, profit = rnorm(n, .02, .3), profit_next = rnorm(n, .02, .3))
  v <- longshot_verdict(good); expect_true(v$passes); expect_gt(v$all[2], 0)
  expect_false(longshot_verdict(mutate(good, profit_next = profit_next - .05))$passes)              # gone a minute later
  expect_false(longshot_verdict(mutate(good, profit = ifelse(day < "2026-07-01", profit - .06, profit)))$passes)   # one half fails
  expect_false(longshot_verdict(mutate(good, profit = rnorm(n, 0, .3)))$passes)
  expect_true(longshot_verdict(good, confirm = TRUE)$passes)
  one_day <- by_day(rep(c(1, -1), 50), rep("d", 100)); expect_equal(unname(one_day), c(0, 0, 0))       # one cluster: no spread
})

test_that("the trailing width uses only minutes before the checkpoint", {
  m <- tibble(start = close - 60 * (3000:1), price = 50000 * exp(cumsum(c(0, rep(c(.001, -.001), length.out = 2999)))))
  w <- trailing_width(m, close, 30)
  expect_equal(w$spot, m$price[m$start == close - 1860])
  expect_equal(w$sd, w$spot * sqrt(1e-6 * 30), tolerance = 1e-6)
  m2 <- m; m2$price[m2$start >= close - 1800] <- m2$price[m2$start >= close - 1800] * 1.5   # later prices don't matter
  expect_equal(trailing_width(m2, close, 30), w)
  expect_equal(longshot_strikes(c(49000, 49950, 50000, 50500, 51000), 50000, 300), c(49950, 50000, 50500, 51000))
})
cat("ok\n")
