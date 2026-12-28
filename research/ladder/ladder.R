#!/usr/bin/env Rscript
# Experiment E4, ladder shape (registry row e4_kink): does a strike priced out of line with its neighbours settle the
# way its neighbours say, by enough to pay Kalshi's fee? Uses the market test's sampled events and their one-minute
# candles (research/market_test/download.R), February to October 2026.
#   Rscript research/ladder/ladder.R [folder]
# November is not downloaded for these events. If the test passes, its confirmation run needs November candles first,
# and is logged in research/registry/holdout.csv.
source("research/ladder/functions.R"); o <- ladder_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
day <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))
files <- list.files(file.path(dir, "kalshi_candles"), pattern = "\\.parquet$", full.names = TRUE)
if (!length(files)) stop("no candles: run research/market_test/download.R first")
candles <- bind_rows(lapply(files, arrow::read_parquet)) |> filter(close > day(o$from), close < day(o$to))
cents <- function(x) sprintf("%+.2f", 100 * x)
ci <- function(v) sprintf("%s (%s to %s)", cents(v[1]), cents(v[2]), cents(v[3]))

k <- ladder_kinks(candles, o)
judged <- k |> filter(left %in% o$minutes, is.finite(fair), abs(z) >= o$near, mid >= o$low, mid <= o$high)
cat(sprintf("%d events from %s to %s; Kalshi's curve fitted at %d event-minutes (%d to %d minutes before settlement).\n",
            n_distinct(k$event), format(as.POSIXct(min(k$close), origin = "1970-01-01", tz = "UTC"), "%b %d"),
            format(as.POSIXct(max(k$close), origin = "1970-01-01", tz = "UTC"), "%b %d, %Y"), n_distinct(k$id[k$left %in% o$minutes]),
            max(o$minutes), min(o$minutes)))
cat(sprintf("%d strike-minutes could be judged (both neighbours quoted, at least %.1f widths from the center, mid %d to %d cents).\n",
            nrow(judged), o$near, 100 * o$low, 100 * o$high))
cat(sprintf("Out of line by more than the fee plus %d cent: %.2f%% of them; also the minute before, with agreeing neighbours: %d.\n",
            100 * o$buffer, 100 * mean(pmax(judged$edge_yes, judged$edge_no) > o$buffer), nrow(ladder_signals(k, o))))

t <- ladder_trades(k, o)
cat(sprintf("\nTrades: %d (one contract, at most one per event, at the first minute a strike qualified).\n", nrow(t)))
if (nrow(t)) {
  cat("Profit per contract in cents, after Kalshi's fee, with 95% intervals resampling whole days:\n")
  rows <- list(all = rep(TRUE, nrow(t)), `buy YES` = t$side == "YES", `buy NO` = t$side == "NO",
               `0.5 to 1.5 widths` = abs(t$z) < 1.5, `beyond 1.5 widths` = abs(t$z) >= 1.5,
               `30 to 55 minutes left` = t$left >= 30, `5 to 29 minutes left` = t$left < 30)
  print(bind_rows(lapply(names(rows), function(n) { x <- t[rows[[n]], ]
    tibble(trades = n, count = nrow(x), cost = if (nrow(x)) sprintf("%.1f", 100 * mean(x$cost)) else "-", edge_seen = if (nrow(x)) cents(mean(x$edge)) else "-",
           profit = if (nrow(x) > 1) ci(by_day(x$profit, x$close, o$draws)) else "-", a_minute_late = if (nrow(x)) cents(mean(x$profit_next, na.rm = TRUE)) else "-") })) |>
    as.data.frame(), row.names = FALSE)
}

v <- ladder_verdict(t, o)
cat(sprintf("\nPass rule: at least %d trades (%d); interval above 0 (%s); above 0 a minute later (%s); above 0 in each half (%s and %s, split at %s).\n",
            o$min_trades, v$trades, if (v$trades) ci(v$all) else "-", cents(v$late), cents(v$halves[1]), cents(v$halves[2]), o$split))
cat(if (v$pass) "Verdict: PASSED. Confirm once on November before using it (download November's candles first; log it in research/registry/holdout.csv).\n"
    else "Verdict: rejected.\n")
saveRDS(t, file.path(dir, "ladder_trades.rds"))
