#!/usr/bin/env Rscript
# Downloads minute-by-minute Kalshi quotes for the sampled events. Safe to stop and rerun.
# Needs research/history/update.R and research/volatility/e5.R to have run. Takes about an hour.
#   Rscript research/market_test/download.R [folder]
source("research/history/sources.R"); source("research/market_test/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
o <- test_settings; rate <- 4
out <- file.path(dir, "kalshi_candles"); dir.create(out, showWarnings = FALSE)
f <- readRDS(file.path(dir, "volatility_forecasts.rds")); f$sd <- f$spot * sqrt(f[[o$model]])
s <- sample_events(f, arrow::read_parquet(file.path(dir, "settlements.parquet")))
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
    k <- f[f$close == e$close[i] & f$left %in% o$left, ]
    use <- unique(unlist(Map(function(spot, sd) pick_strikes(m$floor_strike, spot, sd), k$spot, k$sd)))
    m <- m[m$floor_strike %in% use & m$result %in% c("yes", "no"), ]
    tibble(event = e$event[i], close = e$close[i], ticker = m$ticker, strike = m$floor_strike, won = as.numeric(m$result == "yes"))
  }))
  bodies <- fetch(sprintf("%shistorical/markets/%s/candlesticks?start_ts=%.0f&end_ts=%.0f&period_interval=1", kalshi_url, want$ticker, want$close - 3600, want$close),
                  rate, function(b) grepl('"candlesticks"', b), steady = TRUE)
  d <- bind_rows(lapply(seq_along(bodies), function(i) {
    x <- jsonlite::fromJSON(bodies[i])$candlesticks; if (!NROW(x)) return(NULL)
    tibble(want[i, ], end = as.numeric(x$end_period_ts), bid = dollars(x$yes_bid$close, 0), ask = dollars(x$yes_ask$close, 1), volume = as.numeric(x$volume))
  }))
  arrow::write_parquet(d, paste0(file, ".tmp")); file.rename(paste0(file, ".tmp"), file)
  cat(sprintf("%s group %d of %d: %d events, %d strikes, %d quotes\n", format(Sys.time(), "%H:%M:%S"), g, length(groups), n_distinct(d$event), nrow(want), nrow(d)))
}
cat("up to date\n")
