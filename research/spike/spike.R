#!/usr/bin/env Rscript
# The spike study (research/spike/functions.R): an exploration of February to October 2026, not a registered test.
#   Rscript research/spike/spike.R [folder]
# Needs the BTC history (research/history/update.R), the market test's candles (research/market_test/download.R) and
# E9's (research/longshot/download.R). Takes about two minutes.
source("research/spike/functions.R"); o <- spike_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
read_candles <- function(sub) {
  files <- list.files(file.path(dir, sub), "\\.parquet$", full.names = TRUE)
  if (!length(files)) stop("no candles in ", file.path(dir, sub))
  bind_rows(lapply(files, arrow::read_parquet)) |> filter(close > day_ts(o$from), close <= day_ts(o$to))
}
in_period <- function(close) close > day_ts(o$from) & close <= day_ts(o$to)
quiet_hours <- function(closes) { closes <- sort(unique(closes)); closes[!in_release_hour(closes)] }   # release hours left out

m <- load_minutes(dir); hours <- load_hours(m, load_settlements(dir))
moves <- spike_moves(m[m$start >= day_ts(o$from) - 3 * 86400 & m$start < day_ts(o$to), ])
k <- in_period(moves$end) & is.finite(moves$move)
cat(sprintf("BTC minutes from %s to %s: a %d-minute move of at least 3, 4 and 5 standard deviations in %.2f%%, %.2f%% and %.2f%% of minutes\n",
            o$from, o$to, o$window, 100 * mean(abs(moves$move[k]) >= 3), 100 * mean(abs(moves$move[k]) >= 4), 100 * mean(abs(moves$move[k]) >= 5)))
cat("(a bell curve would give 0.27%, 0.006% and 0.00006%). Hours with a CPI, jobs or Fed release are left out throughout.\n")

# 1. Kalshi's center and width around jumps, on the market test's sampled hours
mt <- read_candles("kalshi_candles"); ladders <- kalshi_ladders(mt, o); closes <- quiet_hours(ladders$close)
cat(sprintf("\n1. KALSHI'S CENTER AROUND A JUMP (%d sampled hours, Kalshi's curve fitted at %s minutes)\n", length(closes), format(nrow(ladders), big.mark = ",")))
cat("   gap: Kalshi's center minus fair value (BTC's price plus Kalshi's usual gap before the jump), in Kalshi's widths;\n")
cat("   positive means past fair value in the jump's direction. width: Kalshi's width against 3 minutes before, beyond time decay.\n")
sets <- list(`3 sd or more` = first_jumps(moves, closes, 3, o$ladder_left, o), `4 sd or more` = first_jumps(moves, closes, 4, o$ladder_left, o),
             `quiet (0.3 to 1 sd)` = quiet_minutes(moves, closes, o$ladder_left, o))
studies <- lapply(sets, center_study, ladders, moves, hours, o)
for (n in names(studies)) {
  s <- studies[[n]] |> filter(k %in% c(-3, 0, 1, 2, 5, 10))
  cat(sprintf("\n   %s: %d jumps\n", n, n_distinct(s$close)))
  print(s |> group_by(k) |> summarise(`minutes after` = first(k), `gap (widths)` = day_ci(gap, close, digits = 3),
          `BTC since (widths)` = sprintf("%+.3f", mean(btc, na.rm = TRUE)), width = sprintf("%+.0f%%", 100 * (exp(mean(width_change, na.rm = TRUE)) - 1)),
          .groups = "drop") |> select(-k) |> as.data.frame(), row.names = FALSE)
}
cat("\n   Does the settlement side with fair value or with Kalshi's center? (in the jump's direction, Kalshi's widths)\n")
for (n in names(studies)) for (kk in c(1, 5)) { s <- studies[[n]] |> filter(k == kk, is.finite(z_signed), is.finite(fair_signed))
  cat(sprintf("   %-20s %d min after: fair minus Kalshi %+.3f; settlement minus Kalshi %s\n", n, kk, mean(s$fair_signed), day_ci(s$z_signed, s$close, digits = 3))) }

# 2. Is Kalshi's width right after a jump?
cat("\n2. KALSHI'S WIDTH AFTER A JUMP: settlement minus Kalshi's center, in its widths\n")
cat("   With a right width the mean square is 1.00 and the share beyond 1.5 widths is what the shape says.\n")
for (n in names(studies)) { w <- width_check(studies[[n]], o = o)
  cat(sprintf("   %-20s", n)); cat(sprintf("  %d min: %.2f, %.1f%%", w$k, w$mean_z2, 100 * w$beyond_1.5)); cat(sprintf("  (shape: 1.00, %.1f%%)\n", 100 * w$shape_says[1])) }

# 3. Long shots after a jump, on every event
ls <- read_candles("longshot_candles"); lcl <- quiet_hours(ls$close)
cat(sprintf("\n3. LONG SHOTS AFTER A JUMP (%s events; strikes above BTC's price with a YES mid of %.0f to %.0f cents), in cents per contract\n",
            format(length(lcl), big.mark = ","), 100 * o$low, 100 * o$high))
cat("   YES - mid: how often YES settled minus its mid. sell at ask: a resting sell's fill held to settlement, before losses to\n")
cat("   being filled just before a move. buy NO: a taker, after the fee. 95% intervals resample whole days.\n")
show_ls <- function(x, label) cat(sprintf("   %-34s %4d events %5d strikes | YES - mid %s | sell at ask %s | buy NO %s\n", label, n_distinct(x$close), nrow(x),
  day_ci(x$yes_minus_mid, x$close, 100), day_ci(x$sell_at_ask, x$close, 100), day_ci(x$buy_no, x$close, 100)))
quiet_ls <- quiet_minutes(moves, lcl, o$longshot_left, o, seed = 2)
show_ls(longshots_after(quiet_ls, ls, 1, o), "quiet minute, 1 minute after")
for (thr in c(3, 4)) { j <- first_jumps(moves, lcl, thr, o$longshot_left, o)
  for (kk in c(1, 5)) { x <- longshots_after(j, ls, kk, o)
    show_ls(x[x$s > 0, ], sprintf("up %g sd+, %d min after", thr, kk)); show_ls(x[x$s < 0, ], sprintf("down %g sd+, %d min after", thr, kk)) } }
j <- first_jumps(moves, lcl, 3, o$longshot_left, o)
path <- function(j) { a <- longshots_after(j, ls, 1, o) |> select(close, ticker, mid1 = mid, spread = ask, bid1 = bid); b <- longshots_after(j, ls, 5, o) |> select(close, ticker, mid5 = mid)
  inner_join(a, b, by = c("close", "ticker")) |> mutate(change = mid5 - mid1, half_spread = (spread - bid1) / 2) }
up <- path(j[j$s > 0, ]); calm <- path(quiet_ls[quiet_ls$s > 0, ])
cat(sprintf("   Mid change from 1 to 5 minutes after: up 3 sd+ %s cents (half the spread %.2f), quiet up-moves %s cents\n",
            day_ci(up$change, up$close, 100), 100 * mean(up$half_spread, na.rm = TRUE), day_ci(calm$change, calm$close, 100)))

# 4. BTC alone, every hour
h <- quiet_hours(hours$close[hours$official & in_period(hours$close)])
cat(sprintf("\n4. BTC ALONE AFTER A JUMP (%s hours): its move to the settlement in the jump's direction, in widths of its volatility\n", format(length(h), big.mark = ",")))
for (thr in o$thresholds) { x <- continuation(first_jumps(moves, h, thr, o$ladder_left, o), moves, hours)
  cat(sprintf("   %g sd or more: %4d hours, %s, same direction %.1f%%\n", thr, nrow(x), day_ci(x$rest, x$close, digits = 3), 100 * mean(x$rest > 0))) }
x <- continuation(quiet_minutes(moves, h, o$ladder_left, o, seed = 3), moves, hours)
cat(sprintf("   quiet (0.3 to 1 sd): %4d hours, %s\n", nrow(x), day_ci(x$rest, x$close, digits = 3)))
