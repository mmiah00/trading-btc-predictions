# Tests for the dashboard's R jobs: Rscript publisher/tests/test_publisher.R (from the project root). No network.
suppressMessages(library(testthat))
source("research/history/sources.R"); source("research/model/functions.R"); source("publisher/functions.R")
t0 <- as.numeric(as.POSIXct("2026-12-28 05:00:00", tz = "UTC"))   # midnight in New York

trade <- function(close, side = "YES", strike = 48199.99, cost = 0.5, made = close - 900, center = 48300, width = 150, nu = 5, event = NULL)
  data.frame(made, event = if (is.null(event)) sprintf("EV%.0f", close) else event, close, center, width, side, strike, cost, contracts = 1, nu)

test_that("shape_z is the inverse of the model's shape", {
  for (nu in c(3.35, 5, 30, Inf)) {
    p <- c(0.01, 0.05, 0.25, 0.5, 0.75, 0.99)
    expect_equal(shape_cdf(shape_z(p, nu), nu), p, tolerance = 1e-9)
  }
})

test_that("a book counts events by New York day, sums an event's trades and matches its summary, in % of the bankroll", {
  d <- rbind(trade(t0 - 3600, cost = 0.4), trade(t0 - 3600, cost = 0.6), trade(t0, side = "NO", cost = 0.3), trade(t0 + 3600, cost = 0.9))
  values <- data.frame(event = unique(d$event), close = unique(d$close), value = c(48300, 48300, 48100))
  s <- score_trades(d, values)
  expect_equal(s$won, c(TRUE, TRUE, FALSE, FALSE))   # 48300 > strike for YES; NO loses when it ends above
  b <- book(s, t0 + 3600)
  expect_equal(b$days$date, c("2026-12-27", "2026-12-28"))   # 11 PM ET belongs to the 27th, midnight to the 28th
  expect_equal(b$days$events, c(1, 2))
  # Dollars over the $25 bankroll (no bankroll logged): both trades of the first hour, +$0.60 and +$0.40, are +4%.
  expect_equal(b$days$netPct, c(4, round(100 * (-0.3 - 0.9) / 25, 2)))
  expect_equal(b$summary$events, 3); expect_equal(b$summary$netPct, sum(b$days$netPct))
  expect_null(b$summary$ci95Pct)                              # too few events for a range
  expect_equal(b$summary$maxDrawdownPct, 4.8)                 # from +4% down to -0.8% ($1.20 of $25)
  expect_null(b$summary$netUsd)                               # no dollars anywhere in the book
  expect_equal(book(s, t0 - 3600)$summary$events, 1)          # nothing after the settlement it is told
  e <- book(s[0, ], t0)
  expect_equal(e$summary$events, 0); expect_null(e$summary$meanPerEventPct); expect_equal(length(e$days), 0)
  # A logged bankroll is used: the same +$1 on a $50 bankroll is +2%.
  d$bankroll <- 50
  expect_equal(book(score_trades(d, values), t0 - 3600)$days$netPct, 2)
})

test_that("the record waits for every trade's settlement value", {
  d <- rbind(trade(t0), trade(t0 + 3600), trade(t0 + 7200))
  s <- score_trades(d, data.frame(event = d$event[c(1, 3)], close = d$close[c(1, 3)], value = 48300))
  expect_equal(settled_through(d, s, t0 + 7200 + 300), t0)      # the second hour is missing, so the third waits too
  expect_equal(settled_through(d, score_trades(d, data.frame(event = d$event, close = d$close, value = 48300)), t0 + 7200 + 300), t0 + 7200)
})

test_that("signals show the model's own chance, only once settled, and only for the past day", {
  d <- rbind(trade(t0 - 30 * 3600), trade(t0, side = "YES", strike = 48199.99), trade(t0 + 3600, side = "NO", strike = 48399.99))
  s <- score_trades(d, data.frame(event = d$event, close = d$close, value = c(48000, 48300, 48300)))
  out <- signals(s, through = t0, generated = t0 + 3600 + 300)$signals
  expect_equal(nrow(out), 1)                                    # 30 hours ago is too old; the last hour isn't counted yet
  expect_equal(out$side, "above"); expect_equal(out$level, 48200); expect_true(out$won)
  expect_equal(out$modelProbability, round(shape_cdf((48300 - 48199.99) / 150, 5), 3))
  no <- signals(s, through = t0 + 3600, generated = t0 + 3900)$signals
  expect_equal(no$side[2], "below")
  expect_equal(no$modelProbability[2], round(1 - shape_cdf((48300 - 48399.99) / 150, 5), 3))
  expect_true(no$won[2])                                        # 48300 is below 48400
  expect_equal(length(signals(s[0, ], t0, t0)$signals), 0)
})

test_that("calibration bins agree with forecasts drawn from the model itself", {
  set.seed(1)
  n <- 30000; close <- t0 + 3600 * (1:n %/% 12)   # 2,500 hours, so chance moves the rates by about 0.01
  f <- data.frame(event = sprintf("EV%.0f", close), close, center = 48000, variance = (0.004)^2, scale = 1, nu = 5)
  values <- data.frame(event = unique(f$event), close = unique(f$close))
  values$value <- 48000 * (1 + 0.004 * shape_z(runif(nrow(values)), 5))   # one settlement per hour, shared by its forecasts
  c <- calibration(f, values, through = max(close), generated = max(close) + 600)
  expect_equal(c$forecasts, sum(c$bins$n)); expect_equal(c$forecasts, n * 10); expect_equal(c$events, nrow(values))
  expect_true(all(abs(c$bins$observed - c$bins$forecast) < 0.04))
  expect_true(all(c$bins$low <= c$bins$observed & c$bins$observed <= c$bins$high))
  # Clustered: 12 forecasts an hour share one settlement, so the range is about sqrt(12) times what 300,000 independent ones give.
  expect_true(all(c$bins$high - c$bins$low > 2 * 1.96 * sqrt(0.05 * 0.95 / n) * 2))
  expect_equal(c$coverage50, 0.5, tolerance = 0.06); expect_equal(c$coverage90, 0.9, tolerance = 0.03)
  early <- calibration(f, values, through = t0 + 3600, generated = t0 + 4000)
  expect_equal(early$events, 2)                                 # only what settled by `through`
  none <- calibration(f[0, ], values, t0, t0)
  expect_equal(none$forecasts, 0); expect_null(none$coverage50)
})

test_that("settlement values are looked up once, after the close, and kept", {
  cache <- tempfile(fileext = ".csv"); asked <- character()
  look <- function(ev) { asked <<- c(asked, ev); if (ev == "LATE") NA_real_ else 48000 }
  v <- settlement_values(c("A", "A", "LATE", "OPEN"), c(t0, t0, t0, t0 + 3600), cache, now = t0 + 300, lookup = look)
  expect_equal(asked, c("A", "LATE"))                          # OPEN hasn't closed; A is asked once
  expect_equal(v$event, "A")                                    # LATE has no value yet, so it isn't kept
  v <- settlement_values(c("A", "LATE"), c(t0, t0), cache, now = t0 + 600, lookup = look)
  expect_equal(asked, c("A", "LATE", "LATE"))                  # A came from the cache
})

test_that("the forecast's shape is complete and ordered", {
  model <- list(version = 6, calibration = NULL)
  f <- list(z = shape_z((seq_len(50) - 0.5) / 50, 3.5), zFan = shape_z(publisher_settings$fan, 3.5))
  expect_length(f$z, 50); expect_true(all(diff(f$z) > 0)); expect_equal(f$z, -rev(f$z))
  expect_true(all(diff(f$zFan) > 0))
})

test_that("the reports pass the page's own data contract", {
  # Node 26 or later runs the dashboard's TypeScript directly; prefer nvm's over an older system one.
  node <- c(Sys.glob(path.expand("~/.nvm/versions/node/v2[6-9]*/bin/node")), Sys.which("node"))[1]
  skip_if(is.na(node) || !nzchar(node), "node isn't installed")
  d <- rbind(trade(t0 - 3600), trade(t0, side = "NO", strike = 48399.99))
  s <- score_trades(d, data.frame(event = d$event, close = d$close, value = 48300))
  f <- data.frame(event = d$event, close = d$close, center = 48250, variance = 1e-5, scale = 1, nu = 5)
  check <- function(kind, x) {
    file <- tempfile(fileext = ".json"); writeLines(to_json(x), file)
    out <- suppressWarnings(system2(node, c("dashboard/scripts/check-publisher.ts", kind, file), stdout = TRUE, stderr = TRUE))
    expect_null(attr(out, "status"), info = paste(kind, paste(out, collapse = "\n")))
  }
  check("portfolio", portfolio(s, t0, t0 + 300))
  check("portfolio", portfolio(s[0, ], t0, t0 + 300))
  check("signals", signals(s, t0, t0 + 300))
  check("signals", signals(s[0, ], t0, t0 + 300))
  check("calibration", calibration(f, data.frame(event = d$event, close = d$close, value = 48300), t0, t0 + 300))
  check("calibration", calibration(f[0, ], data.frame(event = character(), close = numeric(), value = numeric()), t0, t0 + 300))
})
