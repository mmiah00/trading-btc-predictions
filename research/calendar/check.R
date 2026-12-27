#!/usr/bin/env Rscript
# Checks the release calendar against BTC's own reaction, to catch a wrong or missing date. For each past release,
# BTC's variance over the 5 minutes from the release time is compared with the same 5 minutes on ordinary weekdays
# (the 20 before it with no release then). A correct date usually shows a clear jump; the same time a day earlier
# or later should not. A weak reaction alone is not an error: some releases surprise no one.
#   Rscript research/calendar/check.R [folder]
source("research/history/history.R"); source("research/volatility/functions.R"); source("research/calendar/calendar.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); r2 <- c(NA, diff(log(m$price)))^2; at <- function(t) match(t, m$start)
rel <- load_releases(); past <- rel[rel$time + 300 <= max(m$start) & rel$time >= min(m$start) + 40 * 86400, ]
# A minute's return is in its own row (its close against the minute before), so the release minute is row i.
rv <- function(t) { i <- at(t); if (is.na(i)) return(NA_real_); v <- r2[i + 0:4]; if (anyNA(v)) NA_real_ else sum(v) }  # minutes t to t+4
busy <- unique(rel$date)
# The same New York clock time on the 20 weekdays before with no release, so daylight saving changes don't shift it.
ordinary <- function(i) median(vapply(head(same_clock_before(past$date[i], past$time_et[i], busy, 40), 20), rv, 0), na.rm = TRUE)
usual <- vapply(seq_len(nrow(past)), ordinary, 0)
shift <- function(i, days) as.numeric(as.POSIXct(paste(as.Date(past$date[i]) + days, past$time_et[i]), format = "%Y-%m-%d %H:%M", tz = "America/New_York"))
past$ratio <- vapply(past$time, rv, 0) / usual
past$day_before <- vapply(seq_len(nrow(past)), function(i) rv(shift(i, -1)), 0) / usual
past$day_after <- vapply(seq_len(nrow(past)), function(i) rv(shift(i, 1)), 0) / usual
cat(sprintf("%d past release times checked, %s to %s.\n", nrow(past), past$date[1], past$date[nrow(past)]))
cat("Variance in the 5 minutes from the release, against an ordinary weekday at that time (median and share above 3x):\n")
print(as.data.frame(past |> group_by(release) |> summarise(n = n(), median = round(median(ratio, na.rm = TRUE), 1),
  above_3x = sprintf("%.0f%%", 100 * mean(ratio > 3, na.rm = TRUE)), day_before = round(median(day_before, na.rm = TRUE), 1),
  day_after = round(median(day_after, na.rm = TRUE), 1))), row.names = FALSE)
odd <- past[!is.na(past$ratio) & (past$ratio < 1.5 | pmax(past$day_before, past$day_after, na.rm = TRUE) > 2 * past$ratio), ]
cat("\nWorth a second look (weak reaction, or a bigger one a day away):\n")
if (nrow(odd)) print(odd[, c("release", "date", "time_et", "status", "ratio", "day_before", "day_after")] |> mutate(across(ratio:day_after, ~ round(.x, 1))), row.names = FALSE) else cat("none\n")
cat(sprintf("\nThe calendar runs to %s. Add dates before then.\n", format(as.POSIXct(calendar_end(rel), origin = "1970-01-01", tz = "America/New_York"), "%Y-%m-%d")))
