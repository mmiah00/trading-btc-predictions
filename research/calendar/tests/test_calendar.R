# Rscript research/calendar/tests/test_calendar.R
library(testthat); source("research/calendar/calendar.R")
x <- load_releases(); raw <- read.csv(calendar_file, stringsAsFactors = FALSE, na.strings = "")
utc <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d %H:%M")

test_that("release times follow New York time through daylight saving", {
  expect_equal(utc(x$time[x$release == "cpi" & x$date == "2025-01-15"]), "2025-01-15 13:30")   # winter: UTC-5
  expect_equal(utc(x$time[x$release == "cpi" & x$date == "2025-07-15"]), "2025-07-15 12:30")   # summer: UTC-4
  expect_equal(utc(x$time[x$release == "fomc_statement" & x$date == "2025-12-10"]), "2025-12-10 19:00")
})

test_that("the file is consistent", {
  expect_true(all(raw$status %in% c("released", "scheduled", "cancelled")))
  expect_true(all(is.na(raw$date) == (raw$status == "cancelled")))                 # cancelled releases have no date
  expect_false(anyDuplicated(x[, c("release", "date")]) > 0)
  expect_true(all(format(as.Date(x$date), "%u") %in% as.character(1:5)))         # weekdays only
  expect_setequal(x$date[x$release == "fomc_statement"], x$date[x$release == "fomc_press"])
  expect_true(all(x$time_et[x$release %in% c("cpi", "jobs")] == "08:30"))
  expect_true(all(!is.na(raw$source) & grepl("^https://www\\.(bls|federalreserve)\\.gov/", raw$source)))
})
cat("ok\n")
