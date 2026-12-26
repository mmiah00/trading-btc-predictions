#!/usr/bin/env Rscript
# E1: how fast does Kalshi catch up after BTC moves, and is what's left worth more than fees and spread?
# The question, method, and decision rule are in docs/COMPLETE-PLAN.md, Section 9.
#   Rscript research/e1/e1.R [parquet_dir] [last close date to include, UTC, such as 2027-01-05]
# Use the date to keep the last weeks unseen until the final check.
source("research/load.R"); source("research/e1/functions.R")
args <- commandArgs(trailingOnly = TRUE)
dir <- if (length(args)) args[1] else file.path("data", "parquet")
until <- if (length(args) > 1) as.numeric(as.POSIXct(args[2], tz = "UTC")) + 86400 else Inf
o <- e1_settings
compile_book("research/e1")
sec <- function(ns) suppressWarnings(as.numeric(bit64::as.integer64(ns))) / 1e9
between_ns <- function(from, to) bit64::as.integer64(c(from, to)) * bit64::as.integer64(1000000000)

markets <- open_data("kalshi_market", dir) |> distinct(ticker, event_ticker, floor_strike, close_ts) |> collect() |>
  mutate(close = as.numeric(close_ts)) |> filter(startsWith(event_ticker, "KXBTCD-"), !is.na(floor_strike))
seen <- open_data("kalshi_index_5hz", dir) |> summarise(a = min(recv_ns), b = max(recv_ns)) |> collect()
events <- markets |> distinct(event_ticker, close) |>
  filter(close - 300 > sec(seen$a), close - 2 < sec(seen$b), close < until) |> arrange(close)
if (!nrow(events)) stop("no event in ", dir, " has been recorded through its close yet")
results <- open_data("kalshi_lifecycle", dir) |> filter(event_type == "determined") |> distinct(ticker, result) |> collect()
log <- open_data("recorder_event", dir) |> filter(kind %in% c("start", "stop", "disconnect", "gap", "rest_rtt_ns")) |>
  select(recv_ns, kind, feed, detail) |> collect() |> mutate(t = sec(recv_ns))
broken <- sort(log$t[log$kind %in% c("start", "stop") | (log$kind %in% c("disconnect", "gap") & log$feed == "kalshi_markets")])
rtt <- as.numeric(log$detail[log$kind == "rest_rtt_ns"]) / 1e6

load_event <- function(ev, close) {
  from <- close - o$max_left; w <- between_ns(from - 5, close + 1)
  days <- unique(format(as.POSIXct(c(from - 5, close + 1), origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d"))
  get <- function(table, start = w[1]) { a <- start; b <- w[2]; open_data(table, dir) |> filter(date %in% days, recv_ns >= a, recv_ns <= b) }
  mk <- markets |> filter(event_ticker == ev) |> distinct(ticker, floor_strike) |> arrange(floor_strike)
  tickers <- mk$ticker
  k <- get("kalshi_book") |> filter(ticker %in% tickers) |>
    select(recv_ns, conn, seq, kind, ticker, clock, side, price_e4, size_e2) |> collect()
  if (!nrow(k)) return(NULL)
  k$m <- match(as.character(k$ticker), tickers); k$seq <- as.numeric(k$seq)
  k <- k[order(k$m, k$recv_ns, k$seq), ]
  top <- top_of_book(k$m, sec(k$recv_ns), match(as.character(k$conn), unique(as.character(k$conn))), k$seq,
                     as.integer(k$kind == "snapshot"), as.numeric(k$clock), as.integer(k$side == "yes"),
                     as.integer(k$price_e4), as.numeric(k$size_e2), broken[broken >= from - 5 & broken <= close + 1])
  early <- between_ns(from - 65, 0)[1]
  ix <- get("kalshi_index_5hz", early) |> select(recv_ns, value) |> collect() |> mutate(t = sec(recv_ns)) |> arrange(t)
  q <- get("quote", early) |> select(recv_ns, exchange, bid, ask) |> filter(bid > 0, ask > 0) |> collect() |>
    mutate(t = sec(recv_ns)) |> arrange(t)
  grid <- seq(from - 60, close, by = o$step)
  s <- nowcasts(grid, ix, split(q, as.character(q$exchange)), o$step)
  won <- results$result[match(tickers, results$ticker)]
  list(grid = grid, s = s, top = top, strikes = mk$floor_strike, won = c(yes = 1, no = 0)[as.character(won)])
}

all <- list(); leads <- list(); hours <- 0
for (i in seq_len(nrow(events))) {
  ev <- events$event_ticker[i]; close <- events$close[i]
  x <- load_event(ev, close)
  if (is.null(x)) next
  hours <- hours + sum(!is.na(x$s$combined) & x$grid > close - o$max_left) * o$step / 3600
  for (src in names(x$s)) {
    leads[[length(leads) + 1]] <- data.frame(source = src, t(lead_time(x$s[[src]], x$s$index, o$step)))
    for (usd in o$move_usd) for (secs in o$move_sec) {
      d <- study_event(x$grid, x$s[[src]], x$top, x$strikes, close, x$won, usd, secs)
      if (!is.null(d)) all[[length(all) + 1]] <- cbind(event = ev, source = src, d)
    }
  }
}
if (!length(all)) stop("no BTC moves found in the recorded events")
all <- bind_rows(all) |> mutate(distance = cut(abs(z), c(0, .5, 1.5, Inf), c("near", "middle", "far"), include.lowest = TRUE),
                                time_left = cut(left / 60, c(0, 5, 15, 30, 60), c("0-5m", "5-15m", "15-30m", "30-60m")))
dir.create("data/e1", showWarnings = FALSE, recursive = TRUE)
saveRDS(all, "data/e1/moves.rds")

show <- function(d) print(as.data.frame(d), row.names = FALSE)
cents <- function(x) round(100 * x, 2)
events_used <- length(unique(all$event))
cat(sprintf("Events with BTC moves: %d of %d. Hours of usable data: %.1f\n", events_used, nrow(events), hours))
if (length(rtt)) cat(sprintf("Kalshi round trip on the recording machine: median %.0f ms, 95th percentile %.0f ms\n", median(rtt), quantile(rtt, .95)))

cat("\nHow far each BTC price estimate runs ahead of Kalshi's relayed index (seconds, median over events)\n")
show(bind_rows(leads) |> group_by(source) |> summarise(ahead = median(lead, na.rm = TRUE), correlation = round(median(cor, na.rm = TRUE), 2)))

# Share of the fair-value change already in Kalshi's mid. Needs a change of at least 1 cent to be measurable.
curve <- function(d, prefix = "dmid_") {
  d <- d |> filter(abs(dfair) >= 0.01)
  out <- d |> summarise(moves = n_distinct(paste(event, move)), .groups = "drop")
  for (x in o$delays) out[[paste0(x, "s")]] <- (d |> summarise(v = round(median(.data[[paste0(prefix, x)]] / dfair, na.rm = TRUE), 2), .groups = "drop"))$v
  out
}
main <- all |> filter(source == "combined")
near <- main |> filter(distance == "near")
cat("\nCatch-up curve near the money: median share of the move in Kalshi's mid, by seconds after the move\n")
show(near |> group_by(usd, secs) |> curve())
cat("\nThe same if Kalshi tracked BTC perfectly (above 1 means BTC kept going)\n")
show(near |> group_by(usd, secs) |> curve("dbtc_"))
cat("\nCatch-up for $10 moves within 5 s, by strike distance and time left\n")
show(main |> filter(usd == 10, secs == 5) |> group_by(distance, time_left) |> curve())
cat("\nCatch-up near the money for $10 moves within 5 s, by BTC price estimate\n")
show(all |> filter(usd == 10, secs == 5, distance == "near") |> group_by(source) |> curve())

# `claimed` is positive by construction, because only trades that looked good are taken.
# The real test is `after_30s`: the mid 30 seconds later, minus the price paid and the fee.
trades <- function(d, r) {
  d$cost <- d[[paste0("cost_", r)]]; d$n <- d[[paste0("n_", r)]]; d$edge <- d[[paste0("edge_", r)]]
  d |> group_modify(~ {
    g <- .x[!is.na(.x$cost), ]; a <- by_event(g$mark_30 - g$cost, g$event)
    tibble(arrives_ms = 1000 * r, moves = n_distinct(paste(.x$event, .x$move)),
           with_trade = round(n_distinct(paste(g$event, g$move)) / moves, 2), trades = nrow(g),
           claimed = cents(mean(g$edge)), after_30s = cents(a["mean"]), low = cents(a["low"]), high = cents(a["high"]),
           after_60s = cents(mean(g$mark_60 - g$cost, na.rm = TRUE)), settled = cents(mean(g$held - g$cost, na.rm = TRUE)),
           usd_per_day = round(sum((g$mark_30 - g$cost) * g$n, na.rm = TRUE) / hours * 24))
  }) |> ungroup()
}
cat("\nPretend taker trades near the money (cents per contract, after the fee; low-high is the 95% interval)\n")
show(bind_rows(lapply(o$reaction, function(r) near |> group_by(usd, secs) |> trades(r))) |> arrange(usd, secs, arrives_ms))
cat("\nPretend taker trades arriving after 100 ms, $10 moves within 5 s, by strike distance and time left\n")
show(main |> filter(usd == 10, secs == 5) |> group_by(distance, time_left) |> trades(0.1))

if (hours < 14 * 24 * 0.9) cat(sprintf("\nToo early to decide: E1 needs at least 336 hours (two weeks), and this has %.1f.\n", hours))
