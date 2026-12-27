#!/usr/bin/env Rscript
# Downloads one-minute Kalshi quotes for every KXBTCD event from 2026-02-01 to 2026-11-30, for strikes from just below
# BTC's price to 3.5 trailing widths above it, around 30 and 15 minutes before settlement. Safe to stop and rerun.
# Needs research/history/update.R to have run. Takes about five hours.
#   Rscript research/longshot/download.R [folder]
# November is downloaded too but stays unread until the registered test passes (research/registry/holdout.csv).
source("research/history/sources.R"); source("research/history/history.R"); source("research/longshot/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
o <- longshot_settings; rate <- 6
out <- file.path(dir, "longshot_candles"); dir.create(out, showWarnings = FALSE)
day <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))
s <- load_settlements(dir) |> filter(close > day(o$from), close <= day(o$confirm_to), startsWith(event, "KXBTCD-")) |> arrange(close, event)
w <- trailing_width(load_minutes(dir), unique(s$close), o$left)
groups <- split(s, ceiling(seq_len(nrow(s)) / 20))
dollars <- function(x, empty) { v <- as.numeric(x); ifelse(v == empty, NA, v) }
for (g in seq_along(groups)) {
  file <- file.path(out, sprintf("group_%03d.parquet", g))
  if (file.exists(file)) next
  e <- groups[[g]]
  lists <- lapply(fetch(paste0(kalshi_url, "historical/markets?limit=1000&event_ticker=", e$event), rate, function(b) grepl('"markets"', b), steady = TRUE),
                  function(b) jsonlite::fromJSON(b)$markets)
  want <- bind_rows(lapply(seq_len(nrow(e)), function(i) {
    m <- lists[[i]]; if (!NROW(m)) return(NULL)
    k <- w[w$close == e$close[i] & !is.na(w$spot) & !is.na(w$sd), ]
    use <- unique(unlist(Map(function(spot, sd) longshot_strikes(m$floor_strike, spot, sd, o), k$spot, k$sd)))
    m <- m[m$floor_strike %in% use & m$result %in% c("yes", "no"), ]
    tibble(event = e$event[i], close = e$close[i], ticker = m$ticker, strike = m$floor_strike, won = as.numeric(m$result == "yes"))
  }))
  if (!nrow(want)) { arrow::write_parquet(tibble(), file); next }
  bodies <- fetch(sprintf("%shistorical/markets/%s/candlesticks?start_ts=%.0f&end_ts=%.0f&period_interval=1", kalshi_url, want$ticker,
                          want$close - 2100, want$close - 780), rate, function(b) grepl('"candlesticks"', b), steady = TRUE)
  d <- bind_rows(lapply(seq_along(bodies), function(i) {
    x <- jsonlite::fromJSON(bodies[i])$candlesticks; if (!NROW(x)) return(NULL)
    tibble(want[i, ], end = as.numeric(x$end_period_ts), bid = dollars(x$yes_bid$close, 0), ask = dollars(x$yes_ask$close, 1), volume = as.numeric(x$volume))
  }))
  arrow::write_parquet(d, paste0(file, ".tmp")); file.rename(paste0(file, ".tmp"), file)
  cat(sprintf("%s group %d of %d: %d events, %d strikes, %d quotes\n", format(Sys.time(), "%H:%M:%S"), g, length(groups), n_distinct(d$event), nrow(want), nrow(d)))
}
cat("up to date\n")
