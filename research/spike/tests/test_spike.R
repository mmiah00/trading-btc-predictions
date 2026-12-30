# Rscript research/spike/tests/test_spike.R     (no internet needed)
library(testthat); source("research/spike/functions.R")
o <- modifyList(spike_settings, list(vol_minutes = 100, gap = 10))
t0 <- day_ts("2026-03-02 15:00")

# Minutes whose one-minute returns alternate +s and -s, so their standard deviation is s, with a jump of `size`
# standard deviations of a 5-minute move spread over the 5 minutes ending at minute `at` (1-based row).
minutes <- function(n = 400, s = 1e-4, at = NULL, size = 0) {
  r <- rep(c(s, -s), length.out = n); if (!is.null(at)) r[(at - 4):at] <- size * s * sqrt(5) / 5
  tibble(start = t0 + 60 * (seq_len(n) - 1), price = 50000 * exp(cumsum(r)))
}

test_that("a move is sized against the day before its window starts, so the jump doesn't inflate its own yardstick", {
  mv <- spike_moves(minutes(at = 300, size = 6), o)
  expect_equal(mv$end, t0 + 60 * seq_len(400))
  expect_equal(mv$sigma[300], 1e-4, tolerance = 1e-3)            # the window's own returns are left out
  expect_equal(mv$move[300], 6, tolerance = 1e-3)
  expect_lt(max(abs(mv$move[200:290]), na.rm = TRUE), 0.5)        # alternating returns: no 5-minute move to speak of
  expect_true(all(is.na(mv$sigma[1:50])))                         # too little history
})

test_that("the first jump in an event is the earliest, and one within 10 minutes of an earlier jump doesn't count", {
  mv <- tibble(end = t0 + 60 * (1:120), move = 0, price = 1, sigma = 1)
  close <- t0 + 60 * 120
  mv$move[mv$end == close - 60 * 40] <- 3.5; mv$move[mv$end == close - 60 * 35] <- -4.2   # the second is too close to the first
  mv$move[mv$end == close - 60 * 20] <- -5                                             # 20 minutes later: a new jump
  j <- first_jumps(mv, close, 3, c(12, 55), o)
  expect_equal(nrow(j), 1); expect_equal(j$left0, 40); expect_equal(j$s, 1)
  j4 <- first_jumps(mv, close, 4, c(12, 55), o)   # at 4 sd the first counts from 35 minutes, and 20 is 15 minutes after it
  expect_equal(j4$left0, 35); expect_equal(j4$s, -1)
  expect_equal(first_jumps(mv, close, 3, c(12, 25), o)$left0, 20)   # the jump at 35 was 15 minutes before: far enough
  mv$move[mv$end == close - 60 * 27] <- 3.1                         # outside the range, but 7 minutes before the one at 20
  expect_equal(nrow(first_jumps(mv, close, 3, c(12, 25), o)), 0)
  expect_equal(first_jumps(mv, close, 3, c(12, 55), o)$left0, 40)
})

test_that("Kalshi's fitted center and width come back from a ladder priced on the curve", {
  strikes <- seq(49400, 50600, by = 100); close <- t0 + 3600
  candles <- bind_rows(lapply(c(30, 29), function(left) {
    p <- shape_cdf((50020 - strikes) / 250, o$nu)
    tibble(event = "E", close, strike = strikes, end = close - 60 * left, bid = round(p - .005, 2), ask = round(p + .005, 2))
  }))
  candles$bid[candles$bid <= 0] <- NA; candles$ask[candles$ask >= 1] <- NA   # empty sides, as Kalshi shows them
  l <- kalshi_ladders(candles, o)
  expect_equal(sort(l$left), c(29, 30)); expect_equal(l$center, rep(50020, 2), tolerance = 2e-4); expect_equal(l$width, rep(250, 2), tolerance = .03)
})

test_that("the center study measures Kalshi's lag against its usual gap, and the settlement against its center", {
  close <- t0 + 3600; E <- close - 60 * 30; ends <- E + 60 * (-15:12)
  S <- ifelse(ends < E, 50000, 50300)                       # BTC jumps $300 in the minute ending at E
  ladders <- tibble(close, end = ends, center = S + 5 - ifelse(ends >= E & ends <= E + 120, 30, 0), width = 300)   # Kalshi usually $5 above; $30 behind for 3 minutes
  moves <- tibble(end = ends, price = S)
  st <- center_study(tibble(close, end = E, left0 = 30, s = 1), ladders, moves, tibble(close, settle = 50365), modifyList(o, list(after = -3:5)))
  g <- setNames(st$gap, st$k)
  expect_equal(unname(g[c("-3", "0", "2", "3", "5")]), c(0, -0.1, -0.1, 0, 0))
  expect_equal(st$btc[st$k == 1], 0); expect_equal(st$btc[st$k == -3], -1)   # BTC's move from the jump, in Kalshi's widths
  expect_equal(st$z_signed[st$k == 3], (50365 - 50305) / 300); expect_equal(st$fair_signed[st$k == 0], 30 / 300)
  expect_equal(st$width_change[st$k == 0], -0.5 * log(30 / 33))  # width unchanged: only the time left shrinks it
  down <- center_study(tibble(close, end = E, left0 = 30, s = -1), ladders, moves, tibble(close, settle = 50365), modifyList(o, list(after = 0)))
  expect_equal(down$gap, 0.1)                                # signed by the jump's direction
})

test_that("long shots after a jump: YES minus mid, selling at the ask, and buying NO with the fee", {
  close <- t0 + 3600; j <- tibble(close, end = close - 60 * 20, left0 = 20, s = 1)
  candles <- tibble(event = "E", close, ticker = c("A", "B", "C"), strike = c(50500, 50750, 51000), won = c(0, 1, 0),
                    end = close - 60 * 19, bid = c(.09, .19, .005), ask = c(.11, .21, .01))
  x <- longshots_after(j, candles, 1, o)
  expect_equal(x$ticker, c("A", "B"))                        # C's mid is under 2 cents
  expect_equal(x$yes_minus_mid, c(-.10, .80)); expect_equal(x$sell_at_ask, c(.11, -.79)); expect_equal(x$buy_no, c(.09 - fee(.09), .19 - 1 - fee(.19)))
  expect_equal(nrow(longshots_after(j, candles, 2, o)), 0)   # no quote 2 minutes after
})

test_that("BTC's continuation is signed by the jump and sized by the volatility over the time left", {
  close <- t0 + 3600; E <- close - 60 * 25
  moves <- tibble(end = E, price = 50000, sigma = 1e-4)
  x <- continuation(tibble(close, end = E, left0 = 25, s = c(1, -1)), moves, tibble(close, settle = 50000 * exp(5e-4)))
  expect_equal(x$rest, c(1, -1))
})

test_that("the width check compares with the shape's own tail", {
  st <- tibble(k = 1, z = c(0, 2, -2, 0.5), close = t0)
  w <- width_check(st, ks = 1, o = o)
  expect_equal(w$mean_z2, mean(c(0, 4, 4, 0.25))); expect_equal(w$beyond_1.5, 0.5); expect_equal(w$shape_says, 2 * (1 - shape_cdf(1.5, 5)))
})
