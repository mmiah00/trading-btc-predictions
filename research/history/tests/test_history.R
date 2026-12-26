# Rscript research/history/tests/test_history.R     (no internet needed)
library(testthat)
source("research/history/sources.R"); source("research/history/history.R")
real_fetch <- fetch

test_that("months and pages have no gaps or overlaps", {
  t <- as.numeric(as.POSIXct("2024-02-29 13:00:00", tz = "UTC"))
  expect_equal(iso(month_start(t)), "2024-02-01T00:00:00Z"); expect_equal(iso(next_month(t)), "2024-03-01T00:00:00Z")
  expect_equal(iso(next_month(as.numeric(as.POSIXct("2024-12-31", tz = "UTC")))), "2025-01-01T00:00:00Z")
  asked <- NULL
  fetch <<- function(urls, ...) {
    asked <<- urls
    vapply(urls, function(u) {
      a <- as.numeric(as.POSIXct(regmatches(u, gregexpr("[0-9-]+T[0-9:]+Z", u))[[1]], format = "%Y-%m-%dT%H:%M:%SZ", tz = "UTC"))
      t <- rev(seq(a[1], a[2] + 60, by = 60))                      # one extra minute, newest first, as Coinbase may send
      t <- t[t != month_start(a[1]) + 600]                          # and one minute with no trades
      jsonlite::toJSON(cbind(t, 9, 12, 10, 11, 5))
    }, "")
  }
  m <- month_start(t); d <- get_month("coinbase", m, t + 30)
  fetch <<- real_fetch
  expect_equal(d$start, setdiff(seq(m, t - 60, by = 60), m + 600))   # stops at the last finished minute
  expect_equal(unlist(d[1, -1], use.names = FALSE), c(10, 12, 9, 11, 5))   # open, high, low, close, volume
})

test_that("a failed or wrong response is an error, not missing data", {
  expect_false(candle_sources$coinbase$ok('{"message":"rate limit"}')); expect_true(candle_sources$coinbase$ok("[]"))
  expect_false(candle_sources$bitstamp$ok('{"error":"x"}')); expect_null(candle_sources$coinbase$parse("[]"))
})

test_that("settlements resume, stop early, and reject conflicts", {
  mk <- function(i) list(event_ticker = paste0("E", i), close_time = iso(3600 * i), expiration_value = sprintf("%.2f", 100 + i))
  live <- 9:10; asked <- 0; fail_at <- 3
  fetch <<- function(u, ...) {
    asked <<- asked + 1
    if (grepl("/events", u)) return(jsonlite::toJSON(list(cursor = "", events = lapply(rev(live), function(i) list(event_ticker = paste0("E", i), markets = list(mk(i), mk(i))))), auto_unbox = TRUE))
    k <- if (grepl("cursor=", u)) as.integer(sub(".*cursor=", "", u)) else 8L                      # two events per page: k, k-1
    if (asked == fail_at) stop("network down")
    jsonlite::toJSON(list(cursor = if (k > 2) as.character(k - 2) else "", markets = lapply(c(k, k, k - 1), mk)), auto_unbox = TRUE)
  }
  on.exit(fetch <<- real_fetch); dir <- tempfile()
  expect_error(update_settlements(dir), "network down")
  fail_at <- 0; capture.output(update_settlements(dir)); d <- load_settlements(dir)
  expect_equal(d$event, paste0("E", 1:10)); expect_equal(d$value, 101:110); expect_equal(d$close, 3600 * 1:10)
  live <- 9:12; asked <- 0; capture.output(update_settlements(dir))
  expect_equal(nrow(load_settlements(dir)), 12); expect_equal(asked, 2)      # one page of each, then stop
  bad <- mk(1); bad$expiration_value <- "5"; expect_error(event_values(rbind(as.data.frame(mk(1)), as.data.frame(bad))), "two different")
})

test_that("minutes line up and gaps stay missing", {
  c1 <- function(start, p, v = 1) data.frame(start, open = p, high = p, low = p, close = p, volume = v, avg = p)
  m <- build_minutes(c1(c(3480, 3540, 3720), c(100, 102, 104)), c1(c(3540, 3600), c(104, 106)))
  expect_equal(m$start, seq(3480, 3720, 60))
  expect_equal(m$price, c(100, 103, 106, NA, 104)); expect_equal(m$cb_volume, c(1, 1, 0, 0, 1))
  # The 1:00 settlement uses the minute 0:59 to 1:00 and nothing later.
  h <- load_hours(m, tibble(event = "E", close = 7200, value = 55))
  expect_equal(h$close, c(3600, 7200)); expect_equal(h$settle, c(103, 55)); expect_equal(h$official, c(FALSE, TRUE))
})
cat("ok\n")
