#!/usr/bin/env Rscript
# Fits Kalshi's implied distribution through the life of one event, next to the BTC index.
#   Rscript research/market_fit_history.R KXBTCD-26DEC2522 [parquet_dir] [step, seconds] [nu]
# nu sets the tails: Inf is normal, lower is fatter. 5 fitted the first recorded event far better
# than normal; revisit once more events are recorded.
suppressMessages({ library(dplyr); library(pricingcore) })
source("research/load.R")

sec <- function(ns) suppressWarnings(as.numeric(bit64::as.integer64(ns))) / 1e9

# Best bid and ask for every strike at each time in `times`, using only what had arrived.
# Quotes come from the ticker feed, which updates about once a second. E1 needs the full book.
ladder_at <- function(event, times, dir) {
  mk <- open_data("kalshi_market", dir) |> filter(event_ticker == event) |> collect() |> distinct(ticker, floor_strike, close_ts)
  if (!nrow(mk)) stop("event not found: ", event)
  q <- open_data("kalshi_ticker", dir) |> filter(ticker %in% mk$ticker) |>
    select(ticker, recv_ns, yes_bid_e4, yes_ask_e4) |> collect() |> mutate(t = sec(recv_ns)) |> arrange(t)
  one <- function(d, k) {
    i <- findInterval(times, d$t)
    tibble(time = times, strike = k, bid = c(NA, d$yes_bid_e4 / 1e4)[i + 1], ask = c(NA, d$yes_ask_e4 / 1e4)[i + 1])
  }
  s <- split(q, q$ticker)
  out <- bind_rows(lapply(names(s), function(n) one(s[[n]], mk$floor_strike[match(n, mk$ticker)])))
  out |> mutate(bid = ifelse(bid <= 0, NA, bid), ask = ifelse(ask >= 1, NA, ask), close = as.numeric(mk$close_ts[1])) |> arrange(time, strike)
}

if (sys.nframe() == 0) {
  args <- commandArgs(trailingOnly = TRUE)
  if (!length(args)) stop("give an event ticker, such as KXBTCD-26DEC2522")
  dir <- if (length(args) > 1) args[2] else file.path("data", "parquet")
  step <- if (length(args) > 2) as.numeric(args[3]) else 120
  nu <- if (length(args) > 3) as.numeric(args[4]) else 5
  close <- open_data("kalshi_market", dir) |> filter(event_ticker == args[1]) |> head(1) |> collect() |> pull(close_ts) |> as.numeric()
  idx <- open_data("kalshi_index", dir) |> select(recv_ns, value) |> collect() |> mutate(t = sec(recv_ns)) |> arrange(t)
  times <- seq(close - 3600, close - 5, by = step)
  times <- times[times > min(idx$t) + 10 & times < max(idx$t)]
  if (!length(times)) stop("no index data in the last hour of this event")
  L <- ladder_at(args[1], times, dir)
  f <- fit_ladders(L$time, L$strike, L$bid, L$ask, nu = nu)
  spot <- idx$value[findInterval(f$id, idx$t)]
  left <- close - f$id
  print(data.frame(seconds_left = left, index = spot, center_minus_index = round(f$mean - spot, 1), width = round(f$sd, 1),
                   implied_vol = round(100 * annual_vol(implied_variance(f$sd, spot, left)), 1),
                   strikes_used = f$two_sided, outside_quotes = f$outside, largest_miss = round(f$max_miss, 3), crossed = f$crossed), row.names = FALSE)
}
