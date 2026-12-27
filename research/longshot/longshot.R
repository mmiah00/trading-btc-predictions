#!/usr/bin/env Rscript
# E9 (b_longshot_taker): does buying NO on upside strikes priced 2 to 35 cents pay after the one-contract fee?
#   Rscript research/longshot/longshot.R [folder] [--confirm]
# Scores events settling after 2026-02-01 and up to 2026-11-01 by the rule in research/registry/features.csv.
# --confirm scores November 2026 (the confirmation stretch). Only after the test passes, once; log it in research/registry/holdout.csv.
source("research/longshot/functions.R")
args <- commandArgs(trailingOnly = TRUE); confirm <- "--confirm" %in% args; args <- setdiff(args, "--confirm")
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- longshot_settings
day <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))
lo <- day(if (confirm) o$to else o$from); hi <- day(if (confirm) o$confirm_to else o$to)
files <- list.files(file.path(dir, "longshot_candles"), "\\.parquet$", full.names = TRUE)
candles <- bind_rows(lapply(files, arrow::read_parquet)) |> filter(close > lo, close <= hi)
s <- arrow::read_parquet(file.path(dir, "settlements.parquet")) |> filter(close > lo, close <= hi, startsWith(event, "KXBTCD-"))
show <- function(d) print(as.data.frame(d), row.names = FALSE)
iv <- function(v, k = 100) sprintf("%+.2f (%+.2f to %+.2f)", k * v[1], k * v[2], k * v[3])

# Data checks: every event downloaded, and Kalshi's results agree with the official settlement values.
got <- n_distinct(candles$event)
chk <- candles |> distinct(event, ticker, strike, won) |> inner_join(s |> select(event, value), by = "event")
cat(sprintf("%s: events settling %s to %s. Downloaded %d of %d events (%.1f%%).\n", if (confirm) "CONFIRMATION STRETCH" else "Registered period",
            format(as.POSIXct(lo + 3600, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d"), format(as.POSIXct(hi - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d"),
            got, nrow(s), 100 * got / nrow(s)))
cat(sprintf("Data check: market results match the settlement value against the strike for %.2f%% of %d markets.\n",
            100 * mean(chk$won == as.numeric(chk$value > chk$strike)), nrow(chk)))
if (got < 0.98 * nrow(s)) stop("the download is incomplete; run research/longshot/download.R first")

t <- longshot_trades(longshot_quotes(candles, o), o)
cat(sprintf("Qualifying strikes: %d, on %d events and %d days. Average cost of one NO contract %.1f cents, of which fee %.2f cents.\n",
            nrow(t), n_distinct(t$event), n_distinct(t$day), 100 * mean(t$cost), 100 * mean(t$cost - t$no_price)))

cat("\nThe bias: share settled YES minus the YES mid (below 0 means YES was overpriced), and profit per NO contract, in cents.\n",
    "Intervals resample whole days.\n", sep = "")
show(t |> group_by(left, band) |> summarise(trades = n(), yes_mid = sprintf("%.1f", 100 * mean(mid)), settled_yes = sprintf("%.1f", 100 * mean(won)),
  bias = iv(by_day(won - mid, day)), no_cost = sprintf("%.1f", 100 * mean(cost)), profit = iv(by_day(profit, day)), .groups = "drop") |> arrange(-left, band))

v <- longshot_verdict(t, confirm)
cat("\nThe registered rule, pooled over both checkpoints and every qualifying strike (cents per contract):\n")
cat(sprintf("  At the quoted price:            %s\n", iv(v$all)))
if (!confirm) {
  cat(sprintf("  At the next minute's price:     %s\n", iv(v$later)))
  cat(sprintf("  Settling before 2026-07-01:     %s\n", iv(v$first)))
  cat(sprintf("  Settling from 2026-07-01:       %s\n", iv(v$second)))
}
one <- t |> group_by(event, left) |> slice_max(mid, n = 1, with_ties = FALSE) |> ungroup()
cat(sprintf("\nOne trade per event and checkpoint (the qualifying strike nearest the money), a look only: %s on %d trades.\n",
            iv(by_day(one$profit, one$day)), nrow(one)))

cat(sprintf("\nVerdict (b_longshot_taker%s): %s.\n", if (confirm) ", confirmation" else "", if (v$passes) "PASSES" else "does not pass"))
if (!confirm && v$passes) cat("Confirm once with --confirm, and log the run in research/registry/holdout.csv.\n")
if (confirm) cat("Log this run in research/registry/holdout.csv.\n")
saveRDS(t, file.path(dir, sprintf("longshot_trades%s.rds", if (confirm) "_confirm" else "")))
