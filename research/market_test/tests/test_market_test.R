# Rscript research/market_test/tests/test_market_test.R
library(testthat); source("research/market_test/functions.R")

# Made-up hours. Kalshi's width is right times `market_err`; ours is right times `our_err` (random errors in log variance).
fake <- function(n = 400, our_err = 0, market_err = 0, seed = 1, spread = .005) {
  set.seed(seed); close <- as.numeric(as.POSIXct("2026-02-01 01:00", tz = "UTC")) + 3600 * 12 * (0:(n - 1))
  f <- expand.grid(left = test_settings$left, close = close); true <- 1e-5 * exp(rnorm(n, 0, .7))[match(f$close, close)] * f$left / 30
  f$spot <- 70000; f$actual <- true; f$var <- true * exp(rnorm(nrow(f), 0, our_err)); vm <- true * exp(rnorm(nrow(f), 0, market_err))
  strikes <- seq(69000, 71000, 100); cand <- list(); settle <- list()
  # Prices stay at 70000 until 5 minutes left; each horizon is tested on its own settlement draw for simplicity.
  z <- rt(n, 5) * sqrt(3 / 5)
  for (i in seq_len(n)) for (h in test_settings$left) {
    k <- which(f$close == close[i] & f$left == h)
    p <- shape_cdf((70000 - strikes) / (70000 * sqrt(vm[k])), 5); s <- 70000 * exp(z[i] * sqrt(true[k]))
    bid <- floor((p - spread) * 100) / 100; ask <- ceiling((p + spread) * 100) / 100
    cand[[length(cand) + 1]] <- tibble(event = paste0("E", i, "_", h), close = close[i], strike = strikes, won = as.numeric(s > strikes), end = close - 60 * h,
                                       bid = ifelse(bid <= 0, NA, bid), ask = ifelse(ask >= 1, NA, ask), h = h)
  }
  cand <- bind_rows(cand)
  bind_rows(lapply(test_settings$left, function(h) build_tests(cand[cand$h == h, ], f[f$left == h, ], modifyList(test_settings, list(left = h)))))
}

test_that("strikes are chosen near the price", {
  k <- seq(69000, 71000, 100)
  expect_equal(pick_strikes(k, 70010, 100), c(69900, 70000, 70100, 70200) - c(0, 0, 0, 0)); expect_equal(length(pick_strikes(k, 70010, 10)), 4)
})
test_that("quotes come from the right minute, never later", {
  cl <- 1770000000; k <- seq(69800, 70200, 100)
  cand <- bind_rows(lapply(c(-60, 0, 60), function(s) tibble(event = "E", close = cl, strike = k, won = 1, end = cl - 900 + s, bid = c(.8, .7, .5, .3, .1) + s / 6000, ask = bid + .02)))
  d <- build_tests(cand, tibble(close = cl, left = 15, spot = 70000, actual = 1e-6, var = 5e-6), modifyList(test_settings, list(left = 15)))
  expect_equal(d$bid[d$strike == 70000], .5); expect_equal(d$bid_next[d$strike == 70000], .51)
})
test_that("a tail setting per row is used row by row", {
  cl <- 1770000000; k <- seq(69800, 70200, 100); cand <- tibble(event = "E", close = cl, strike = k, won = 1, end = cl - 900, bid = c(.8, .7, .5, .3, .1), ask = bid + .02)
  f <- tibble(close = cl, left = 15, spot = 70000, actual = 1e-6, var = 5e-6); s <- modifyList(test_settings, list(left = 15))
  a <- build_tests(cand, f |> mutate(nu = 3), s); b <- build_tests(cand, f, s)
  expect_equal(a$p_model, shape_cdf((70000 - k) / (70000 * sqrt(5e-6)), 3)); expect_false(isTRUE(all.equal(a$p_model, b$p_model)))
})
test_that("trades pay the ask, the fee, and settle correctly", {
  d <- tibble(bid = c(.40, .40, .40), ask = c(.42, .42, .42), bid_next = c(.40, .40, .50), ask_next = c(.42, .60, .52), won = c(1, 0, 1))
  expect_equal(trade(d, rep(.5, 3)), d$won - .42 - fee(.42, 100)); expect_true(all(is.na(trade(d, rep(.41, 3)))))
  expect_equal(trade(d, rep(.3, 3)), (1 - d$won) - .60 - fee(.4, 100))
  expect_equal(is.na(trade(d, rep(.5, 3), 1)), c(FALSE, TRUE, TRUE))       # price ran away
})
test_that("a better forecast is found, and a worse one is not", {
  good <- fake(our_err = 0, market_err = .8); bad <- fake(our_err = .8, market_err = 0)
  gap <- function(d) mean(log_loss(d$p_width, d$won) - log_loss(d$p_market, d$won))
  expect_lt(gap(good), 0); expect_gt(gap(bad), 0)
  a <- function(d) fit_blend(d$won, d$p_width, d$p_market)
  expect_gt(a(good)[1], .6); expect_lt(a(bad)[1], .25); expect_gt(a(bad)[2], .7)
  expect_gt(mean(trade(good, good$p_width), na.rm = TRUE), 0); expect_lt(mean(trade(bad, bad$p_width), na.rm = TRUE), 0)
  b <- add_blend(good); ok <- !is.na(b$p_blend); expect_gt(sum(ok), 500)
  expect_lt(mean(log_loss(b$p_blend, b$won)[ok] - log_loss(b$p_market, b$won)[ok]), 0)
})
cat("ok\n")
