# Rscript research/maker/tests/test_maker.R     (no internet or recordings needed)
library(testthat); source("research/maker/functions.R")

# Two hours of made-up kalshi_shadow output, as the engine writes it (engine/src/shadow.cpp).
settles1 <- 1798491600000; settles2 <- settles1 + 3600000   # Dec 28, 21:00 and 22:00 UTC (Monday, 4 and 5 p.m. New York)
orders <- data.frame(
  model = c("generous", "strict", "strict"), event = c("E1", "E1", "E1"), settles = settles1, order = c(1, 1, 2),
  ticker = "T", strike = 48800, decided = settles1 - 3000000, live = settles1 - 2999000, price = c(8, 8, 9), ahead = c(700, 700, 500),
  p1 = 0.05, margin = 0.01, delta = 1e-4, dollar_vol = 3, delay = 0.2, mean = 48500, width = 150, center = 48500, tau = 3000,
  cancel = c(NA, settles1 - 2990000, NA), cancel_reason = c("", "margin", ""), dead = c(NA, settles1 - 2989000, NA),
  trades_at = 1, volume_at = 10, trades_through = 0, fill = c(settles1 - 2995000, NA, settles1 - 2900000),
  bid_before = 7, ask_before = 8, bid_after = 7, ask_after = 8,
  p1_fill = c(0.05, NA, 0.06), center_fill = 48500, p1_10 = c(0.06, NA, 0.07), center_10 = 48500,
  p1_60 = c(0.07, NA, 0.08), center_60 = 48500, p1_300 = c(0.10, NA, 0.04), center_300 = 48500, result = c(0, 0, 1))
events <- data.frame(model = c("generous", "strict", "generous", "strict"), event = c("E1", "E1", "E2", "E2"),
                     settles = c(settles1, settles1, settles2, settles2), seconds_window = 3600, seconds_open = c(3000, 3000, 0, 0),
                     seconds_candidate = c(20, 40, 0, 0), quotes = c(1, 2, 0, 0), fill = c(settles1 - 2995000, settles1 - 2900000, NA, NA),
                     blocked = c("cutoff: 600 s", "cutoff: 600 s", "release hour: 3000 s; cutoff: 600 s", "release hour: 3000 s; cutoff: 600 s"))

test_that("markouts are price minus 100 p1 for a sold YES, with no maker fee", {
  f <- fills(orders)
  expect_equal(nrow(f), 2)
  g <- f[f$model == "generous", ]
  expect_equal(c(g$m0, g$m10, g$m60, g$m300), c(3, 2, 1, -2))
  expect_equal(g$settle, 8)                     # NO won: we keep the 8 cents
  s <- f[f$model == "strict", ]
  expect_equal(s$settle, 9 - 100)               # YES won: we pay out a dollar for 9 cents
  expect_equal(s$residual, 100 * (0.04 - 1))
  expect_equal(as.character(g$left), "30-50 min")  # 49.9 minutes before settlement
  expect_equal(g$tier, "US hours")              # 3:10 p.m. New York on a Monday
})

test_that("E10-M's YES bids mark to 100 p1 minus the price; its asks as E9-M's", {
  o <- orders; o$side <- c("yes", "no", "no"); o$price[1] <- 75; o$p1_fill[1] <- 0.78; o$p1_300[1] <- 0.80; o$result[1] <- 1
  f <- fills(o)
  g <- f[f$model == "generous", ]
  expect_equal(c(g$m0, g$m300), c(3, 5))       # bought YES at 75 with p1 at 78, then 80
  expect_equal(g$settle, 25)                   # YES won: a dollar for 75 cents
  s <- f[f$model == "strict", ]
  expect_equal(s$settle, 9 - 100)              # the ask, as before
  t <- side_table(f)
  expect_equal(t$side, c("YES ask", "YES bid"))
})

test_that("E10-M's margin table: seconds in range that no strike cleared", {
  e <- events; e$seconds_in_range <- c(100, 200, 50, 0)
  m <- margin_table(e)
  expect_equal(m$model, c("strict", "generous"))
  expect_equal(m$margin_blocked, c("80%", "87%"))   # strict: (200 - 40) / 200; generous: (100 - 20 + 50) / 150
  expect_equal(m$hours_never_cleared, c(0, 1))
})

test_that("fills in a cancel's flight are flagged", {
  o <- orders; o$fill[2] <- o$cancel[2] + 500; o$p1_fill[2] <- 0.05; o$p1_300[2] <- 0.2
  f <- fills(o)
  expect_equal(f$in_flight, c(FALSE, TRUE, FALSE))
})

test_that("the hours table counts hours allowed, quoted and filled", {
  h <- hours_table(events)
  expect_equal(h$model, c("strict", "generous"))
  expect_equal(h$allowed, c(1, 1)); expect_equal(h$quoted, c(1, 1)); expect_equal(h$filled, c(1, 1))
  expect_equal(h$fill_rate, c("100%", "100%"))
})

test_that("rows written twice are read once", {
  d <- tempfile(); dir.create(d)
  write.csv(rbind(orders, orders), file.path(d, "orders.csv"), row.names = FALSE)
  write.csv(rbind(events, events[1, ]), file.path(d, "events.csv"), row.names = FALSE)
  write.csv(data.frame(model = "strict", event = "E1", order = 1, ts = 1, price = 8, count = 10, through = 0, volume_at = 10,
                       ahead = 700, filled = 0)[c(1, 1), ], file.path(d, "trades.csv"), row.names = FALSE)
  s <- shadow_read(d)
  expect_equal(nrow(s$orders), 3); expect_equal(nrow(s$events), 4); expect_equal(nrow(s$trades), 1)
})

test_that("mean_se reports a standard error, and copes with one or no values", {
  expect_equal(mean_se(c(1, 3)), "+2.00 (1.00)")
  expect_equal(mean_se(5), "+5.00 (n = 1)")
  expect_equal(mean_se(c(NA_real_)), "none")
})
