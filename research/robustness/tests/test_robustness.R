# Rscript research/robustness/tests/test_robustness.R     (no internet needed)
library(testthat); source("research/robustness/functions.R"); o <- stop_settings
ts <- function(x, tz = "America/New_York") as.numeric(as.POSIXct(x, tz = tz))

test_that("candidates: one qualifying strike per event, release hours left out, New York days", {
  close <- c(rep(ts("2026-03-02 10:00"), 3), rep(ts("2026-03-02 11:00"), 2), ts("2026-03-02 20:00"), ts("2026-03-02 21:00"))
  x <- tibble(event = c("A", "A", "A", "B", "B", "C", "D"), close, left = 30, ask = c(.03, .15, .25, .05, .02, .10, .08),
              won = c(0, 1, 1, 0, 0, 0, 0))
  rel <- ts("2026-03-02 10:00")                                        # in [10:00, 11:00): B's hour, not A's
  near <- e9m_candidates(x, rel, o, "nearest"); far <- e9m_candidates(x, rel, o, "farthest")
  expect_equal(near$event, c("A", "C", "D")); expect_equal(near$ask, c(.15, .10, .08)); expect_equal(far$ask, c(.03, .10, .08))
  expect_equal(near$profit, c(.15 - 1, .10, .08))
  expect_equal(near$nyday, c("2026-03-02", "2026-03-02", "2026-03-02"))   # 21:00 New York is March 3 in UTC
  expect_equal(nrow(e9m_candidates(x, ts("2026-03-02 09:00"), o, "random")), 3)   # 09:00 is in A's hour (09:00 to 10:00): B, C, D left
  expect_false("A" %in% e9m_candidates(x, ts("2026-03-02 09:00"), o, "random")$event)
})

test_that("the tilt makes the share of won events among fills `shift` higher", {
  won <- rep(c(1, 0), c(100, 900))
  a <- tilt_for(tibble(won), .02); p <- .1
  expect_equal(p * (1 + a) / (p * (1 + a) + 1 - p), .12)
  expect_equal(tilt_for(tibble(won), 0), 0)
  set.seed(2); f <- replicate(200, { k <- fills(won, .5, a); c(sum(k), mean(won[k])) })
  expect_equal(mean(f[1, ]), 500, tolerance = .01); expect_equal(mean(f[2, ]), .12, tolerance = .03)
})

test_that("a stop fires when the day's or the run's realized loss reaches it, even if the day ends better", {
  go <- function(days, oo = o) { p <- unlist(days); run_test(p, as.numeric(p < 0), rep(seq_along(days), lengths(days)), 1, 0, oo) }
  # day 1: four losses of 90 cents (-3.60 by the fourth result), then +1; day 2: small wins
  fails <- modifyList(o, list(day_pause = FALSE))                                    # Decision 80 as registered
  s <- go(list(c(-.9, -.9, -.9, -.9, 1), rep(.1, 5)), fails)
  expect_equal(unname(s["day_stop"]), 1); expect_equal(unname(s["total_stop"]), 0); expect_equal(unname(s["fills"]), 10)
  expect_equal(unname(s["fail"]), 1); expect_equal(unname(s["paused"]), 0)
  expect_equal(unname(s["low_day"]), -3.6, tolerance = 1e-9); expect_equal(unname(s["profit"]), -2.1, tolerance = 1e-9)
  # Decision 93: the day pauses after its fourth result, so the +1 never fills, and day 2 trades as usual
  s <- go(list(c(-.9, -.9, -.9, -.9, 1), rep(.1, 5)))
  expect_equal(unname(s["day_stop"]), 1); expect_equal(unname(s["paused"]), 1); expect_equal(unname(s["fail"]), 0)
  expect_equal(unname(s["fills"]), 9); expect_equal(unname(s["profit"]), -3.1, tolerance = 1e-9)
  # three bad days in a row: each pauses at -3.60, and the third crosses -10 in total, which fails the test
  s <- go(rep(list(c(-.9, -.9, -.9, -.9, .5)), 3))
  expect_equal(unname(s["paused"]), 3); expect_equal(unname(s["fills"]), 12); expect_equal(unname(s["fail"]), 1)
  expect_equal(unname(s["low_total"]), -10.8, tolerance = 1e-9)
  s <- go(rep(list(c(-.9, -.9, -.9, .5)), 4))
  expect_equal(unname(s["day_stop"]), 0); expect_equal(unname(s["total_stop"]), 0)   # -2.2 a day: -8.8 after 4 days, -9.3 at worst
  expect_equal(unname(s["low_total"]), -9.3, tolerance = 1e-9)
  s <- go(rep(list(c(-.9, -.9, -.9, .5)), 5))
  expect_equal(unname(s["total_stop"]), 1); expect_equal(unname(s["fail"]), 1)       # -10.6 at day 5's second loss
  s <- go(list(c(.1, .1, .1, -.9, -.9, -.9, -.9)), modifyList(o, list(fills = 3)))
  expect_equal(unname(s["fills"]), 3); expect_equal(unname(s["day_stop"]), 0)          # the test ended at 3 fills
})

test_that("day blocks keep each day's hours together; shuffling keeps the day sizes", {
  c <- tibble(nyday = rep(c("d1", "d2"), c(3, 5)), profit = c(-1, -1, -1, rep(.1, 5)), won = c(1, 1, 1, rep(0, 5)))
  small <- modifyList(o, list(days = 1, draws = 200, day_stop = 2.5, day_pause = FALSE))
  b <- simulate_tests(c, 1, 0, "days", small)
  expect_true(all(b$fills %in% c(3, 5))); expect_equal(mean(b$day_stop), mean(b$fills == 3))   # only day 1 trips it
  e <- simulate_tests(c, 1, 0, "events", small)
  expect_true(all(e$fills %in% c(3, 5))); expect_lt(mean(e$day_stop), mean(b$day_stop))        # three losses together are rarer
})

test_that("E10-M candidates: a strike's first trade, release hours and 8 a.m. to noon left out", {
  close <- c(rep(ts("2026-03-02 14:00"), 4), rep(ts("2026-03-02 09:00"), 2), rep(ts("2026-03-02 15:00"), 2))
  s <- tibble(event = c("A", "A", "A", "A", "B", "B", "C", "C"), ticker = c("A1", "A1", "A2", "A2", "B1", "B1", "C1", "C1"),
              close, time = close - 60 * c(50, 40, 45, 35, 50, 40, 50, 40), contracts = 1, taker_yes = TRUE,
              taker_price = c(.20, .30, .12, .25, .20, .20, .15, .30), taker_won = c(0, 0, 1, 1, 0, 0, 0, 0))
  s$maker_profit <- s$taker_price - s$taker_won
  rel <- ts("2026-03-02 14:30")                                        # in C's hour [14:00, 15:00)
  c1 <- e10m_candidates(s, rel, e10m_settings, "strike")
  expect_equal(c1$event, "A")                                          # B settles at 9 a.m., C is in a release hour
  expect_true(c1$price %in% c(.20, .12))                               # one of A's strikes, at its first trade
  expect_equal(c1$profit, c1$price - c1$won)
  e <- e10m_candidates(s, numeric(), e10m_settings, "earliest")
  expect_equal(e$event, c("A", "C")); expect_equal(e$price, c(.20, .15)); expect_equal(e$nyday, c("2026-03-02", "2026-03-02"))
  expect_equal(nrow(e10m_candidates(s, numeric(), modifyList(e10m_settings, list(skip_hours = integer())), "earliest")), 3)
})
