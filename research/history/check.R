#!/usr/bin/env Rscript
# Checks the downloaded BTC history: coverage, agreement between exchanges, and how close our
# settlement estimate comes to Kalshi's official values.
#   Rscript research/history/check.R [folder]
source("research/history/history.R")
args <- commandArgs(trailingOnly = TRUE)
dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); s <- load_settlements(dir)
utc <- function(t) as.POSIXct(t, origin = "1970-01-01", tz = "UTC")
show <- function(d) print(as.data.frame(d), row.names = FALSE)
m$year <- format(utc(m$start), "%Y")

cat(sprintf("Minutes: %s to %s\n", utc(min(m$start)), utc(max(m$start))))
show(m |> group_by(year) |> summarise(minutes = n(), coinbase_pct = round(100 * mean(!is.na(coinbase)), 2), bitstamp_pct = round(100 * mean(!is.na(bitstamp)), 2),
  neither = sum(is.na(price)), typical_gap_bp = round(median(1e4 * abs(coinbase / bitstamp - 1), na.rm = TRUE), 2),
  over_50bp = sum(abs(coinbase / bitstamp - 1) > .005, na.rm = TRUE),
  vol_pct = round(100 * sqrt(mean(diff(log(price))^2, na.rm = TRUE) * 525600)), cb_btc_per_day = round(sum(cb_volume) / (n() / 1440)), bs_btc_per_day = round(sum(bs_volume) / (n() / 1440)))))
r <- rle(is.na(m$price)); e <- cumsum(r$lengths); g <- data.frame(from = utc(m$start[e - r$lengths + 1]), minutes = r$lengths)[r$values, ]
cat("\nLongest stretches with no price from either exchange\n"); show(head(g[order(-g$minutes), ], 5))

cat(sprintf("\nOfficial settlements: %d events, %s to %s, %d not on the hour, %d hours with two events\n", nrow(s), utc(min(s$close)), utc(max(s$close)),
            sum(s$close %% 3600 != 0), sum(duplicated(s$close))))
x <- s |> inner_join(m |> transmute(close = start + 60, cb_avg, bs_avg, avg, price, year), by = "close")
cat("\nOur estimate minus the official value, in basis points (1 bp is about $5 at $50,000)\n")
err <- function(v) 1e4 * (v / x$value - 1)
show(bind_rows(lapply(c("cb_avg", "bs_avg", "avg", "price"), function(n) data.frame(estimate = n, e = err(x[[n]]), year = x$year))) |> group_by(estimate, year) |>
  summarise(events = sum(!is.na(e)), average = round(mean(e, na.rm = TRUE), 2), typical = round(median(abs(e), na.rm = TRUE), 2),
            p95 = round(quantile(abs(e), .95, na.rm = TRUE), 2), worst = round(max(abs(e), na.rm = TRUE), 1), .groups = "drop"))
x$e <- err(x$avg); cat("\nLargest disagreements\n")
show(head(x[order(-abs(x$e)), ] |> transmute(event, close = utc(close), official = value, coinbase = round(cb_avg, 2), bitstamp = round(bs_avg, 2), bp = round(e, 1)), 8))
h <- load_hours(m, s)
cat(sprintf("\nHourly settlements available: %d, of which %d official. Hours with no value: %d\n", sum(!is.na(h$settle)), sum(h$official), sum(is.na(h$settle))))
