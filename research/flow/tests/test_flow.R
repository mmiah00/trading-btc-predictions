# Rscript research/flow/tests/test_flow.R     (no internet needed)
library(testthat); source("research/flow/functions.R"); o <- flow_settings
t0 <- day_ts("2026-03-02 15:00")   # a Monday, 10:00 in New York

test_that("a page of trades parses the taker's side, sizes, prices and fractional times", {
  body <- '{"trades":[
    {"trade_id":"a","ticker":"T1","count_fp":"17.00","yes_price_dollars":"0.9900","no_price_dollars":"0.0100","taker_outcome_side":"no",
     "taker_book_side":"ask","taker_side":"no","created_time":"2026-03-15T21:59:58.11624Z","is_block_trade":false},
    {"trade_id":"b","ticker":"T1","count_fp":"3.00","yes_price_dollars":"0.4200","no_price_dollars":"0.5800","taker_outcome_side":"yes",
     "taker_book_side":"bid","taker_side":"yes","created_time":"2026-03-15T21:59:48Z","is_block_trade":true}],"cursor":"abc"}'
  x <- parse_trades(body)
  expect_equal(x$trade_id, c("a", "b")); expect_equal(x$contracts, c(17, 3)); expect_equal(x$yes_price, c(.99, .42))
  expect_equal(x$taker_yes, c(FALSE, TRUE)); expect_equal(x$block, c(FALSE, TRUE))
  expect_equal(x$time[1], day_ts("2026-03-15 21:59:58") + 0.11624, tolerance = 1e-6)
  legacy <- parse_trades('{"trades":[{"trade_id":"c","ticker":"T2","count_fp":"1.00","yes_price_dollars":"0.0500","taker_side":"yes","created_time":"2026-03-15T21:00:00Z"}],"cursor":""}')
  expect_true(legacy$taker_yes); expect_false(legacy$block)                   # older records: taker_side, no block flag
  expect_equal(nrow(parse_trades('{"trades":[],"cursor":""}')), 0)
  expect_error(parse_trades('{"trades":[{"trade_id":"d","ticker":"T","count_fp":"1","yes_price_dollars":"0.5","created_time":"2026-03-15T21:00:00Z"}]}'))
})

test_that("each trade is scored for the taker after the fee, and the resting order gets the opposite before it", {
  t <- tibble(won = c(1, 1, 0, 0), contracts = c(10, 1, 100, 5), yes_price = c(.30, .95, .30, .08), taker_yes = c(TRUE, FALSE, FALSE, TRUE))
  s <- score_trades(t)
  expect_equal(s$taker_price, c(.30, .05, .70, .08)); expect_equal(s$taker_won, c(1, 0, 1, 0))
  expect_equal(s$taker_profit, s$taker_won - s$taker_price - fee(s$taker_price, s$contracts))
  expect_equal(s$taker_profit[1], 1 - .30 - fee(.30, 10)); expect_equal(s$maker_profit, s$taker_price - s$taker_won)
  expect_equal(s$maker_profit + s$taker_profit, -fee(s$taker_price, s$contracts))   # the fee is all that leaves the pair
})

test_that("trades fall in the fixed groups, New York sessions included, and the jump flag looks only backward", {
  close <- t0 + 3600; ends <- t0 + 60 * (-30:60)
  moves <- tibble(end = ends, price = 50000, move = 0)
  moves$move[moves$end == t0 + 600] <- 3.4                                   # a jump in the minute ending 10:10
  t <- tibble(close, strike = c(50250, 49750, 50250, 50250), time = c(t0 + 610, t0 + 900, t0 + 590, t0 + 2000),
              contracts = c(5, 50, 500, 5000), taker_price = c(.05, .5, .95, .2), taker_yes = c(TRUE, FALSE, TRUE, TRUE))
  g <- flow_groups(t, moves, o)
  expect_equal(as.character(g$price_band), c("under 10c", "35-65c", "90c or more", "10-35c"))
  expect_equal(as.character(g$size), c("1-9", "10-99", "100-999", "1,000 or more"))
  expect_equal(as.character(g$left), c("45-60", "45-60", "45-60", "15-30"))
  expect_equal(as.character(flow_groups(mutate(t[1, ], time = close - 3 * 3600), moves, o)$left), "over 60")
  expect_equal(g$session, rep("weekday, US hours", 4))
  expect_equal(g$after_jump, c("after a jump", "no recent jump", "no recent jump", "no recent jump"))   # 15 minutes later is too late; before it, not yet
  expect_equal(g$upside, c(TRUE, FALSE, TRUE, TRUE)); expect_equal(g$side[2], "taker long NO")
  sat <- flow_groups(mutate(t[1, ], time = day_ts("2026-03-07 15:00"), close = time + 1800), moves, o)
  night <- flow_groups(mutate(t[1, ], time = day_ts("2026-03-03 06:00"), close = time + 1800), moves, o)   # 01:00 in New York
  evening <- flow_groups(mutate(t[1, ], time = day_ts("2026-03-03 22:00"), close = time + 1800), moves, o)
  expect_equal(c(sat$session, night$session, evening$session), c("weekend", "weekday, overnight", "weekday, evening"))
})

test_that("the summary weights by contracts and resamples whole days", {
  t <- tibble(close = t0 + 86400 * c(0, 0, 1, 2), contracts = c(1, 3, 2, 2), taker_profit = c(-.1, .1, -.05, .05),
              maker_profit = c(.08, -.12, .04, -.06), taker_won = c(0, 1, 0, 1), taker_price = c(.1, .9, .05, .95), g = "x")
  s <- flow_summary(t, "g", modifyList(o, list(draws = 200)))
  expect_equal(s$contracts, 8); expect_equal(s$days, 3); expect_equal(s$taker, (-.1 + .3 - .1 + .1) / 8)
  expect_equal(s$maker, (.08 - .36 + .08 - .12) / 8); expect_equal(s$hit_rate, 5 / 8); expect_equal(s$breakeven, (.1 + 2.7 + .1 + 1.9) / 8)
  expect_lte(s$taker_low, s$taker); expect_gte(s$taker_high, s$taker); expect_equal(s$share, 1)
})

test_that("the registered slice is the cheap side, 30 to 60 minutes before settlement, without block trades", {
  close <- t0 + 3600
  t <- tibble(close, time = close - 60 * c(45, 45, 45, 45, 29.9, 30, 59.9, 60, 45), taker_price = c(.10, .3499, .35, .09, .2, .2, .2, .2, .2),
              block = c(rep(FALSE, 8), TRUE))
  expect_equal(in_cheap_side(t), c(TRUE, TRUE, FALSE, FALSE, FALSE, TRUE, TRUE, FALSE, FALSE))
})

test_that("stage 1 sums the slice by day from files, and the verdict needs the interval above 0", {
  close <- t0 + 3600 * c(1, 1, 1, 25, 25)
  trades <- tibble(event = c("A", "A", "A", "B", "B"), close, time = close - 60 * c(40, 40, 10, 50, 50), contracts = c(10, 30, 99, 5, 5),
                   yes_price = c(.20, .80, .20, .25, .25), taker_yes = c(TRUE, FALSE, TRUE, TRUE, TRUE), won = c(0, 1, 0, 1, 0),
                   block = c(FALSE, FALSE, FALSE, FALSE, TRUE))
  f <- tempfile(fileext = ".parquet"); arrow::write_parquet(trades, f)
  d <- cheap_side_days(f)
  # A: YES bought at 20c lost (resting order +0.20 x 10); NO bought at 20c (YES 80c) lost too (+0.20 x 30); the trade
  # 10 minutes before is outside. B: YES at 25c won (resting order -0.75 x 5); its block trade is left out.
  expect_equal(d$day, close[c(1, 4)] %/% 86400); expect_equal(d$contracts, c(40, 5)); expect_equal(d$profit, c(8, -3.75))
  expect_equal(d$events, c(1, 1)); expect_equal(d$trades, c(2, 1))
  v <- cheap_side_verdict(d, modifyList(cheap_side_settings, list(draws = 200)))
  expect_equal(v$estimate, (8 - 3.75) / 45); expect_false(v$pass)            # one losing day of two: the interval reaches below 0
  win <- tibble(day = 1:30, events = 1, trades = 1, contracts = 100, profit = 1 + (1:30) %% 3)
  expect_true(cheap_side_verdict(win, modifyList(cheap_side_settings, list(draws = 200)))$pass)
})

test_that("plateau checks: each limit moved 20% either way, and the slice split by month and by settlement hour", {
  nb <- cheap_side_neighbors()
  expect_equal(names(nb), c("registered", "from 8 cents", "from 12 cents", "under 28 cents", "under 42 cents",
                            "from 24 minutes", "from 36 minutes", "under 48 minutes", "under 72 minutes"))
  expect_equal(nb[["under 42 cents"]]$high, .42); expect_equal(nb[["from 24 minutes"]]$left, c(24, 60)); expect_equal(nb[["under 72 minutes"]]$left, c(30, 72))
  # A settles 10:00 New York time on March 2, B 20:00 on April 1. A's trade at 40c is only in "under 42 cents"; B's trade
  # 70 minutes before is only in "under 72 minutes".
  close <- c(t0 + 3600, t0 + 3600, day_ts("2026-04-02 00:00"), day_ts("2026-04-02 00:00"))
  trades <- tibble(event = c("A", "A", "B", "B"), close, time = close - 60 * c(40, 40, 45, 70), contracts = c(10, 7, 5, 3),
                   yes_price = c(.20, .40, .25, .20), taker_yes = TRUE, won = c(0, 0, 1, 0), block = FALSE)
  f <- tempfile(fileext = ".parquet"); arrow::write_parquet(trades, f)
  p <- cheap_side_plateau_days(f)
  reg <- p$neighbors |> filter(variant == "registered") |> select(day, events, trades, profit, contracts)
  expect_equal(reg, cheap_side_days(f))                                       # the registered slice, as stage 1 computes it
  wide <- p$neighbors |> filter(variant == "under 42 cents"); expect_equal(sum(wide$contracts), 22); expect_equal(sum(wide$profit), 2 + 2.8 - 3.75)
  late <- p$neighbors |> filter(variant == "under 72 minutes"); expect_equal(sum(late$contracts), 18)
  expect_equal(p$months$month, c("2026-03", "2026-04")); expect_equal(p$months$profit, c(2, -3.75))
  expect_equal(p$hours$hours, c("08-12", "20-24"))
  pl <- cheap_side_plateau(p, modifyList(cheap_side_settings, list(draws = 50)))
  expect_equal(as.character(pl$neighbors$group), names(nb)); expect_false(pl$holds)   # one month of two is positive

  # Decision 90's group rule: two-thirds of groups positive, none with its interval entirely below zero.
  win <- function(shift) tibble(day = 1:30, events = 1, trades = 1, contracts = 100, profit = shift + (1:30) %% 3 - 1)
  q <- list(neighbors = bind_rows(lapply(names(nb), function(v) mutate(win(1), variant = v))),
            months = bind_rows(mutate(win(1), month = "a"), mutate(win(1), month = "b"), mutate(win(-.1), month = "c")),
            hours = bind_rows(mutate(win(1), hours = "00-04"), mutate(win(1), hours = "04-08"), mutate(win(1), hours = "08-12")))
  o50 <- modifyList(cheap_side_settings, list(draws = 50))
  expect_true(cheap_side_plateau(q, o50)$holds)                               # one month a little negative, interval across 0
  q$months$profit[q$months$month == "c"] <- -2 - (1:30) %% 3 / 10
  expect_false(cheap_side_plateau(q, o50)$holds)                              # that month's interval is entirely below 0
})
