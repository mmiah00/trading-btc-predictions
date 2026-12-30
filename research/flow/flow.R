#!/usr/bin/env Rscript
# Who takes liquidity on KXBTCD, and who loses (research/flow/functions.R). An exploration of February to October 2026.
#   Rscript research/flow/flow.R [folder]
# Needs the trades (research/flow/download.R) and the BTC history (research/history/update.R).
source("research/flow/functions.R"); o <- flow_settings; options(width = 250)
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
files <- list.files(file.path(dir, "kalshi_trades"), "\\.parquet$", full.names = TRUE)
if (!length(files)) stop("no trades: run research/flow/download.R first")
cols <- c("ticker", "event", "close", "strike", "won", "time", "contracts", "yes_price", "taker_yes", "block")
all <- bind_rows(lapply(files, arrow::read_parquet, col_select = all_of(cols))) |> filter(close > day_ts(o$from), close <= day_ts(o$to))
m <- load_minutes(dir); moves <- spike_moves(m[m$start >= day_ts(o$from) - 3 * 86400 & m$start < day_ts(o$to), ])
header <- sprintf("%s events from %s to %s: %s trades in %s markets, %s contracts. Block trades left out: %.2f%% of contracts.\n",
                  format(n_distinct(all$event), big.mark = ","), o$from, o$to, format(nrow(all), big.mark = ","), format(n_distinct(all$ticker), big.mark = ","),
                  format(round(sum(all$contracts)), big.mark = ","), 100 * sum(all$contracts[all$block]) / sum(all$contracts))
t <- all |> filter(!block) |> select(close, strike, won, time, contracts, yes_price, taker_yes); rm(all); invisible(gc())
t <- t |> score_trades() |> flow_groups(moves, o)

cents <- function(x) sprintf("%+.2f", 100 * x)
show <- function(s, title) {
  cat("\n", title, "\n", sep = "")
  keys <- setdiff(names(s), c("trades", "contracts", "share", "days", "hit_rate", "breakeven", "taker", "taker_low", "taker_high", "maker", "maker_low", "maker_high"))
  out <- s[keys]
  out$trades <- format(s$trades, big.mark = ","); out$`share of contracts` <- sprintf("%.1f%%", 100 * s$share)
  out$`taker hit rate` <- sprintf("%.1f%%", 100 * s$hit_rate); out$`break-even` <- sprintf("%.1f%%", 100 * s$breakeven)
  out$`taker, after fee` <- sprintf("%s (%s to %s)", cents(s$taker), cents(s$taker_low), cents(s$taker_high))
  out$`resting order` <- sprintf("%s (%s to %s)", cents(s$maker), cents(s$maker_low), cents(s$maker_high))
  print(as.data.frame(out), row.names = FALSE)
}

cat(header)
cat("Profit per contract in cents, weighted by contracts and held to settlement. The resting order's is the taker's before the fee, with\n")
cat("the sign flipped (no maker fee on KXBTCD). 95% intervals resample whole days. A group where takers lose is one a resting order wants to meet.\n")

show(flow_summary(t |> mutate(all = "all trades"), "all"), "ALL TRADES")
show(flow_summary(t, "side"), "BY THE TAKER'S SIDE")
show(flow_summary(t, c("side", "price_band")), "BY SIDE AND THE PRICE THE TAKER PAID")
show(flow_summary(t |> mutate(price_band = factor(price_band, o$price_labels)), c("price_band", "left")), "BY THE PRICE THE TAKER PAID (either side) AND MINUTES BEFORE SETTLEMENT")
show(flow_summary(t, "size"), "BY TRADE SIZE (contracts)")
show(flow_summary(t, "left"), "BY MINUTES BEFORE SETTLEMENT")
show(flow_summary(t, "session"), "BY TIME (New York)")
show(flow_summary(t, "after_jump"), sprintf("AFTER A JUMP (a %g sd %d-minute BTC move ending in the %d minutes before)", o$jump, spike_settings$window, o$jump_minutes))
ls <- t |> filter(upside, taker_yes, taker_price >= .03, taker_price <= .20, (close - time) / 60 >= 10, (close - time) / 60 <= 60)
show(flow_summary(ls |> mutate(all = "upside long shots"), "all"),
     "E9-M'S SLICE: takers buying YES at 3 to 20 cents on strikes above BTC's price, 60 to 10 minutes before settlement")
show(flow_summary(ls, "size"), "  ... by trade size")
show(flow_summary(ls, "session"), "  ... by time")
show(flow_summary(ls, "after_jump"), "  ... after a jump")
