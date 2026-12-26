#!/usr/bin/env Rscript
# Prices one recorded event with pricing core v0 and shows it next to Kalshi's quotes.
# A sanity check, not evidence of edge.
#   Rscript research/price_event.R KXBTCD-26DEC2522 [parquet_dir] [EWMA half-life, seconds]
suppressMessages({ library(dplyr); library(pricingcore) })
source("research/load.R")
args <- commandArgs(trailingOnly = TRUE)
if (!length(args)) stop("give an event ticker, such as KXBTCD-26DEC2522")
ev <- args[1]
dir <- if (length(args) > 1) args[2] else file.path("data", "parquet")
half_life <- if (length(args) > 2) as.numeric(args[3]) else 900
sec <- function(ns) suppressWarnings(as.numeric(bit64::as.integer64(ns))) / 1e9

mk <- open_data("kalshi_market", dir) |> filter(event_ticker == ev) |> collect() |> distinct(ticker, floor_strike, close_ts)
if (!nrow(mk)) stop("event not found in ", dir)
close <- as.numeric(mk$close_ts[1])
idx <- open_data("kalshi_index", dir) |> select(recv_ns, source_ts_ms, value) |> collect() |>
  mutate(recv = sec(recv_ns), s = as.numeric(source_ts_ms) / 1000) |> arrange(recv) |> distinct(s, .keep_all = TRUE)
tick <- open_data("kalshi_ticker", dir) |> filter(ticker %in% mk$ticker) |> collect() |> mutate(recv = sec(recv_ns)) |> arrange(recv)

for (tau in c(1800, 900, 300, 60, 30, 10)) {
  now <- close - tau
  seen <- idx[idx$recv <= now, ]            # only what had arrived by then
  if (!nrow(seen) || now - max(seen$recv) > 5) { cat(sprintf("\n%d seconds left: no index data\n", tau)); next }
  m <- seen[seen$s %% 60 == 0, ]
  v <- if (nrow(m) > 1) tail(ewma_variance(m$s, m$value, half_life), 1) else NA
  if (is.na(v)) { cat(sprintf("\n%d seconds left: volatility not warmed up\n", tau)); next }
  win <- seen$value[seen$s >= close - 60 & seen$s <= close - 1]
  q <- tick |> filter(recv <= now) |> group_by(ticker) |> slice_tail(n = 1) |> ungroup() |> inner_join(mk, by = "ticker") |>
    mutate(bid = yes_bid_e4 / 1e4, ask = yes_ask_e4 / 1e4, mid = (bid + ask) / 2) |> filter(mid > 0.03, mid < 0.97) |> arrange(floor_strike)
  # If the recording computer's clock ran slow, prints look like they came from the future.
  # The newest print then gives the better estimate of the time left.
  tau_now <- min(tau, close - max(seen$s))
  if (tau - tau_now > 0.5) cat(sprintf("\n(recorder clock about %.0f s slow)", tau - tau_now))
  l <- price_ladder(tail(seen$value, 1), tau_now, v, q$floor_strike, sum_obs = sum(win), n_obs = length(win))
  cat(sprintf("\n%d seconds left: index %.2f, volatility %.0f%%, %d window prints received\n", tau, tail(seen$value, 1), 100 * annual_vol(v), length(win)))
  print(data.frame(strike = q$floor_strike, z = round(l$z, 2), model = round(l$p, 3), bid = q$bid, ask = q$ask), row.names = FALSE)
}
