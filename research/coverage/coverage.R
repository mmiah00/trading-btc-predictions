#!/usr/bin/env Rscript
# Which recorded hours are complete enough to use (Phase 0 exit gate): Rscript research/coverage/coverage.R [parquet_dir]
# Run after pull.sh and convert.R. Saves one row per hour to data/coverage_hours.csv. The rules are in coverage/functions.R.
source("research/coverage/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "parquet")
o <- coverage_rules; x <- judge(coverage_hours(dir), o)
write.csv(x, file.path("data", "coverage_hours.csv"), row.names = FALSE)
utc <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%b %d %H:%M")

cat(sprintf("Recorded hours: %d, from %s to %s UTC (by settlement time).\n", nrow(x), utc(min(x$close)), utc(max(x$close))))
cat(sprintf("Complete: %d. With all seven exchanges as well: %d. Kalshi's Thursday pause: %d (not counted).\n\n",
            sum(x$complete), sum(x$all_venues), sum(x$maintenance)))
print(as.data.frame(x |> group_by(date) |> summarise(hours = n(), complete = sum(complete), all_venues = sum(all_venues),
  worst_index_quiet = max(index_quiet), worst_kalshi_quiet = max(kalshi_quiet), disconnects = sum(disconnects),
  restarts = sum(restarts), rest_errors = sum(rest_errors), clock_ms = round(max(clock_ms), 3), .groups = "drop")), row.names = FALSE)

cat("\nLongest silence in an hour, in seconds (median and worst across hours):\n")
q <- grep("_quiet$", names(x), value = TRUE)
print(data.frame(feed = sub("_quiet", "", q), median = sapply(q, function(k) round(median(x[[k]]), 1)),
                 worst = sapply(q, function(k) round(max(x[[k]]), 1)), row.names = NULL), row.names = FALSE)

bad <- x[!x$complete & !x$maintenance, ]
if (nrow(bad)) {
  why <- function(r) paste(c(if (r$index_seconds < o$index_seconds) sprintf("index %d of 3600 seconds", r$index_seconds),
    if (r$settle_prints < 60) sprintf("settlement window %d of 60 prints", r$settle_prints),
    if (r$index_quiet > o$index_quiet) sprintf("index silent %.0fs", r$index_quiet),
    if (r$kalshi_quiet > o$kalshi_quiet) sprintf("Kalshi silent %.0fs", r$kalshi_quiet),
    if (r$coinbase_quiet > o$exchange_quiet) sprintf("Coinbase silent %.0fs", r$coinbase_quiet),
    if (r$bitstamp_quiet > o$exchange_quiet) sprintf("Bitstamp silent %.0fs", r$bitstamp_quiet),
    if (r$clock_ms > o$clock_ms) sprintf("clock off %.2f ms", r$clock_ms)), collapse = "; ")
  cat("\nIncomplete hours (ending at, UTC):\n")
  for (i in seq_len(nrow(bad))) cat(sprintf("  %s  %s\n", utc(bad$close[i]), why(bad[i, ])))
}
run <- longest_run(x)
cat(sprintf("\nLongest run of complete hours: %d (%.1f days)%s. The Phase 0 gate needs 336 (two weeks).\n", run$hours, run$hours / 24,
            if (run$hours) sprintf(", %s to %s UTC", utc(run$from), utc(run$to)) else ""))
cat("Book checks against Kalshi's REST snapshots: run recorder/build/verify data/raw (it holds every book in memory, so not on the server).\n")
