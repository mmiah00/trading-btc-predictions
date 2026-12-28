# Rscript research/ladder/tests/test_ladder.R
suppressMessages(library(testthat)); source("research/ladder/functions.R")
close0 <- as.numeric(as.POSIXct("2026-03-02 15:00", tz = "UTC"))

# A ladder quoted 1 cent wide around a Student-t curve at every minute from 56 to 5 before settlement.
ladder <- function(close = close0, center = 50000, width = 200, strikes = seq(49600, 50400, 100), settle = 50100) {
  p <- shape_cdf((center - strikes) / width, 5); bid <- floor(p * 100) / 100
  bind_rows(lapply(5:56, function(m) tibble(event = paste0("E", close), close, ticker = paste0("T", strikes), strike = strikes,
                                            won = as.numeric(settle > strikes), end = close - 60 * m, bid, ask = bid + .01, volume = 1)))
}
# Moves one strike's quote by `by` (negative: cheaper) at the given minutes before settlement.
kink <- function(d, strike, minutes, by) {
  k <- d$strike == strike & (d$close - d$end) %/% 60 %in% minutes; d$bid[k] <- d$bid[k] + by; d$ask[k] <- d$ask[k] + by; d
}

test_that("a clean ladder has no edge anywhere", {
  k <- ladder_kinks(ladder())
  expect_equal(sort(unique(k$left)), 5:56)
  expect_true(all(abs(k$center - 50000) < 15) && all(abs(k$width - 200) / 200 < .1))
  expect_true(all(k$edge_yes < 0 | is.na(k$edge_yes)) && all(k$edge_no < 0 | is.na(k$edge_no)))
  expect_true(all(is.na(k$fair[k$strike %in% c(49600, 50400)])))        # no neighbour on one side
  expect_equal(nrow(ladder_trades(k)), 0)
  d <- kink(ladder(), 50200, c(30, 29), -.04); set.seed(2)
  expect_equal(ladder_trades(ladder_kinks(d[sample.int(nrow(d)), ])), ladder_trades(ladder_kinks(d)))   # row order doesn't matter
})

test_that("a strike 4 cents cheap for two minutes in a row is bought once, at the first minute it qualifies", {
  d <- kink(ladder(), 50200, c(30, 29, 20, 19), -.04)                    # z = -1, about 12 cents
  t <- ladder_trades(ladder_kinks(d))
  expect_equal(nrow(t), 1); expect_equal(t$strike, 50200); expect_equal(t$side, "YES"); expect_equal(t$left, 29)
  expect_true(t$edge > .015 && t$edge < .05)
  expect_equal(t$cost, t$ask + fee(t$ask)); expect_equal(t$profit, 0 - t$cost)   # settled at 50,100: below the strike
  expect_equal(t$ask_next, .13)                                                      # 28 minutes left: the clean quote
  expect_equal(t$profit_next, 0 - (t$ask_next + fee(t$ask_next)))
})

test_that("rich strikes are sold through NO, and one-minute gaps, near-the-money strikes and missing neighbours are skipped", {
  t <- ladder_trades(ladder_kinks(kink(ladder(), 49800, c(40, 39), .04)))  # z = 1, about 87 cents: YES too dear
  expect_equal(t$side, "NO"); expect_equal(t$price, 1 - t$bid); expect_equal(t$profit, 0 - t$cost)   # settled above 49,800
  expect_equal(nrow(ladder_trades(ladder_kinks(kink(ladder(), 50200, 30, -.04)))), 0)                # one minute only
  expect_equal(nrow(ladder_trades(ladder_kinks(kink(ladder(), 50300, c(30, 29), -.04)))), 0)         # pushed below 4 cents
  expect_equal(nrow(ladder_trades(ladder_kinks(kink(ladder(), 50000, c(30, 29), -.05)))), 0)         # near the money
  gappy <- kink(ladder(), 50200, c(30, 29), -.04) |> filter(strike != 50100)
  expect_equal(nrow(ladder_trades(ladder_kinks(gappy))), 0)          # no neighbour below; and 50,300 sits next to the outlier
  k <- ladder_kinks(kink(ladder(), 50200, c(30, 29), -.04)) |> filter(left == 29)
  expect_gt(abs(k$gap_below - k$gap_above)[k$strike == 50300], .02)  # its neighbours disagree, so it is not judged
})

test_that("each event trades at most once, and the pass rule needs every part", {
  two <- bind_rows(kink(kink(ladder(), 50200, c(40, 39), -.04), 49800, c(30, 29), .04),
                   kink(ladder(close0 + 3600), 50200, c(10, 9), -.04))
  t <- ladder_trades(ladder_kinks(two))
  expect_equal(nrow(t), 2); expect_equal(t$left[t$close == close0], 39)
  o <- modifyList(ladder_settings, list(min_trades = 4, draws = 200))
  days <- as.numeric(as.POSIXct(c("2026-03-02", "2026-04-02", "2026-08-02", "2026-09-02"), tz = "UTC")) + 3600
  good <- tibble(close = days, profit = c(.05, .04, .06, .03), profit_next = .02)
  expect_true(ladder_verdict(good, o)$pass)
  expect_false(ladder_verdict(mutate(good, profit_next = -.01), o)$pass)                 # gone a minute later
  expect_false(ladder_verdict(mutate(good, profit = c(.05, .04, -.2, .03)), o)$pass)       # second half below 0
  expect_false(ladder_verdict(good[1:3, ], o)$pass)                                         # too few trades
  expect_false(ladder_verdict(good[1:2, ], o)$pass)                                         # and nothing after July
})
