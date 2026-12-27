# Rscript research/coverage/tests/test_coverage.R
suppressMessages(library(testthat)); source("research/coverage/functions.R")

test_that("silences are measured inside each hour, including at its edges", {
  expect_equal(hour_quiet(c(10, 20, 3590, 3700, 7300), c(0, 3600, 7200)), c(3570, 3500, 3500))
  expect_equal(hour_quiet(c(10, 9000), c(0, 3600, 7200)), c(3590, 3600, 1800))   # an hour with no data at all
  expect_equal(hour_quiet(numeric(0), c(0, 3600)), c(3600, 3600))
  expect_equal(hour_quiet(seq(0, 7199.8, by = .2), c(0, 3600)), c(.2, .2), tolerance = 1e-6)
  expect_equal(hour_quiet(seq(0, 7199, by = .2), c(0, 3600)), c(.2, 1), tolerance = 1e-6)        # data ending a second early
})

test_that("Kalshi's Thursday pause is found in New York time", {
  utc <- function(s) as.numeric(as.POSIXct(s, tz = "UTC"))
  expect_equal(maintenance(utc(c("2027-01-07 09:00", "2027-01-07 10:00", "2027-01-07 08:00", "2027-01-07 11:00", "2027-01-06 09:00"))),
               c(TRUE, TRUE, FALSE, FALSE, FALSE))                              # EST: 3 and 4 a.m. ET start at 08:00 and 09:00 UTC
  expect_equal(maintenance(utc(c("2026-07-02 08:00", "2026-07-02 09:00", "2026-07-02 10:00"))), c(TRUE, TRUE, FALSE))   # EDT
})

test_that("runs of complete hours skip over maintenance but not over missing or bad hours", {
  close <- as.numeric(as.POSIXct("2027-01-06 00:00", tz = "UTC")) + 3600 * 1:48    # Wednesday and Thursday
  x <- tibble(close = close, complete = TRUE, maintenance = maintenance(close))
  expect_equal(longest_run(x)$hours, 46)                                          # 48 hours less the two paused ones
  expect_equal(longest_run(x[!x$maintenance, ])$hours, 46)                        # paused hours not recorded at all
  y <- x; y$complete[10] <- FALSE; expect_equal(longest_run(y)$hours, 36)    # hours 11 to 48, less the two paused
  z <- x[-20, ]; expect_equal(longest_run(z)$hours, 26)                           # an hour missing from the record
  expect_equal(longest_run(mutate(x, complete = FALSE))$hours, 0)
})
cat("ok\n")
