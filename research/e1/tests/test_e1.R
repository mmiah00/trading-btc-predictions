# Rscript research/e1/tests/test_e1.R
library(testthat)
source("research/e1/functions.R"); compile_book("research/e1")

row <- function(m, t, conn, seq, kind, clock, side, price, size) data.frame(m, t, conn, seq, kind, clock, side, price, size)
snap <- function(m, t, conn, seq, clock) rbind(row(m, t, conn, seq, 1L, clock, 1L, 4000L, 500), row(m, t, conn, seq, 1L, clock, 0L, 5800L, 300))
run <- function(d, broken = numeric(0)) top_of_book(d$m, d$t, d$conn, d$seq, d$kind, d$clock, d$side, d$price, d$size, broken)

test_that("book replay follows the recording rules", {
  d <- rbind(snap(1L, 10, 1L, 1, 100),
             row(1L, 11, 1L, 2, 0L, 100, 1L, 4100L, 100),    # already in the snapshot
             row(1L, 12, 1L, 3, 0L, 101, 1L, 4100L, 100),    # new best bid
             row(1L, 13, 1L, 4, 0L, 101, 1L, 4100L, -100),   # same clock, removes it
             row(1L, 14, 1L, 5, 0L, 102, 1L, 3000L, 100),    # not at the top: no output
             row(1L, 15, 2L, 1, 0L, 103, 1L, 4500L, 100),    # new connection, no snapshot yet
             snap(1L, 16, 2L, 2, 104), snap(2L, 20, 2L, 3, 105))
  o <- run(d)
  expect_equal(o$market, c(1, 1, 1, 1, 1, 2))
  expect_equal(o$t, c(10, 12, 13, 15, 16, 20))
  expect_equal(o$bid, c(.40, .41, .40, NA, .40, .40))
  expect_equal(o$ask, c(.42, .42, .42, NA, .42, .42))
  expect_equal(o$bid_size[1:2], c(5, 1)); expect_equal(o$ask_size[1], 3)
  o <- run(snap(1L, 10, 1L, 1, 100), broken = c(5, 12))
  expect_equal(o$t, c(10, 12)); expect_true(is.na(o$bid[2]))
  empty <- row(1L, 10, 1L, 1, 1L, 100, NA_integer_, NA_integer_, NA_real_)
  expect_true(all(is.na(run(empty)$bid)))
  d <- rbind(snap(1L, 10, 1L, 1, 100), snap(2L, 11, 1L, 2, 100))
  q <- quote_at(run(d), c(1, 1, 2, 2), c(9, 50, 10.5, 11))
  expect_equal(q$bid, c(NA, .4, NA, .4))
})

test_that("fees match Kalshi's formula", {
  expect_equal(fee(.5, 100), .0175); expect_equal(fee(.5, 1), .02); expect_equal(fee(.1, 100), .0063)
})

# A made-up hour: BTC is a random walk with jumps, and Kalshi prices it perfectly but `lag` seconds late.
fake <- function(lag, seed = 1, half_spread = .005, reverse = FALSE) {
  set.seed(seed); o <- e1_settings; close <- 3700
  grid <- seq(0, close, by = o$step); n <- length(grid)
  jump <- numeric(n); at <- seq(round(200 / o$step), n - round(120 / o$step), by = round(60 / o$step))
  size <- sample(c(-1, 1), length(at), TRUE) * 25; jump[at] <- size
  if (reverse) jump[at + round(3 / o$step)] <- -size
  s <- 50000 + cumsum(jump + rnorm(n, 0, .15))
  strikes <- seq(49500, 50500, by = 100)
  every <- seq(1, n, by = 2); tt <- grid[every]
  src <- s[pmax(every - round(lag / o$step), 1)]
  top <- bind_rows(lapply(seq_along(strikes), function(m) {
    p <- shape_cdf((src - strikes[m]) / (4 * sqrt(pmax(close - tt, 1))), o$nu)
    data.frame(market = m, t = tt, bid = p - half_spread, bid_size = 50, ask = p + half_spread, ask_size = 50)
  }))
  top$bid[top$bid <= 0] <- NA; top$ask[top$ask >= 1] <- NA
  study_event(grid, s, top, strikes, close, as.numeric(s[n] > strikes), 20, 1, o)
}
ratio <- function(d, x) { d <- d[abs(d$dfair) >= .01, ]; median(d[[paste0("dmid_", x)]] / d$dfair, na.rm = TRUE) }

test_that("the analysis recovers a known delay", {
  d <- fake(1.6)
  expect_gt(length(unique(d$move)), 40)
  expect_lt(abs(ratio(d, 1)), .1)
  expect_lt(abs(ratio(d, 2) - 1), .1)
  got <- !is.na(d$cost_0.5)
  expect_gt(mean((d$mark_30 - d$cost_0.5)[got], na.rm = TRUE), .01)   # stale quotes really do pay
  expect_equal(sum(!is.na(d$cost_2)), 0)                              # but not once Kalshi has caught up
})

test_that("an instant market offers nothing", {
  d <- fake(0)
  expect_lt(abs(ratio(d, 0.25) - 1), .1)   # its quotes refresh every 0.1 s
  for (r in e1_settings$reaction) expect_equal(sum(!is.na(d[[paste0("cost_", r)]])), 0)
})

test_that("moves that reverse show up as losses", {
  d <- fake(1.6, reverse = TRUE); got <- !is.na(d$cost_0.5)
  expect_gt(sum(got), 20)
  expect_gt(mean(d$edge_0.5[got]), 0)
  expect_lt(mean((d$mark_30 - d$cost_0.5)[got], na.rm = TRUE), 0)
})

test_that("price estimates use only the past, and lead times are measured correctly", {
  set.seed(2); step <- .05; grid <- seq(0, 600, by = step)
  true <- 50000 + cumsum(rnorm(length(grid), 0, .5))
  pick <- seq(1, length(grid), by = 4)
  index <- data.frame(t = grid[pick] + .8, value = true[pick])
  cb <- data.frame(t = grid + .1, bid = true + 30, ask = true + 30.02)
  q <- list(coinbase = cb, kraken = transform(cb, bid = bid - 50, ask = ask - 50))
  n <- nowcasts(grid, index, q, step)
  expect_lt(abs(mean(n$coinbase - true, na.rm = TRUE)), 2)
  expect_equal(unname(lead_time(n$combined, n$index, step)["lead"]), .8, tolerance = .2)
  half <- grid <= 300
  cut <- nowcasts(grid[half], index[index$t <= 300, ], lapply(q, function(x) x[x$t <= 300, ]), step)
  expect_equal(cut$combined, n$combined[half])
})

test_that("intervals resample whole events", {
  x <- by_event(rep(c(-1, 1), each = 50), rep(1:20, each = 5))
  expect_equal(unname(x["mean"]), 0); expect_lt(x["low"], 0); expect_gt(x["high"], 0)
  expect_true(is.na(by_event(1:4, 1:4)["low"]))
})
cat("ok\n")
