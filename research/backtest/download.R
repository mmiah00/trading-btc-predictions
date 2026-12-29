#!/usr/bin/env Rscript
# Downloads Kalshi's one-minute quotes for every KXBTCD event in the go-live stretch, for the strikes the market test
# would pick (within 1.6 of our widths of BTC, or the nearest 4, at 30, 15 and 5 minutes before settlement).
# Needs research/backtest/golive.R forecasts first. Safe to stop and rerun. About half an hour.
#   Rscript research/backtest/download.R
# Kalshi moves settled markets to its historical tier after a while, so each step tries the regular tier first.
source("research/history/sources.R"); source("research/backtest/functions.R")
dir <- file.path("data", "history"); o <- backtest_settings; rate <- 6
f <- readRDS(file.path("data", "backtest", "golive_forecasts.rds")); f$sd <- f$spot * sqrt(f$var)
out <- file.path("data", "backtest", "golive_candles"); dir.create(out, showWarnings = FALSE, recursive = TRUE)
s <- load_settlements(dir) |> filter(close > day_ts(o$golive_from), close <= day_ts(o$golive_to), startsWith(event, "KXBTCD-")) |>
  arrange(close) |> distinct(close, .keep_all = TRUE)
ok <- function(field) function(b) grepl(paste0('"', field, '"'), b, fixed = TRUE)
groups <- split(s, ceiling(seq_len(nrow(s)) / 20))
for (g in seq_along(groups)) {
  file <- file.path(out, sprintf("group_%03d.parquet", g))
  if (file.exists(file)) next
  e <- groups[[g]]
  markets <- function(tier) lapply(fetch(paste0(kalshi_url, tier, "?limit=1000&event_ticker=", e$event), rate, ok("markets"), steady = TRUE),
                                   function(b) jsonlite::fromJSON(b)$markets)
  lists <- markets("markets"); old <- which(vapply(lists, NROW, 0L) == 0)
  if (length(old)) lists[old] <- markets("historical/markets")[old]
  want <- bind_rows(lapply(seq_len(nrow(e)), function(i) {
    m <- lists[[i]]; if (!NROW(m)) return(NULL)
    k <- f[f$close == e$close[i], ]; strike <- as.numeric(m$floor_strike)
    use <- unique(unlist(Map(function(spot, sd) pick_strikes(strike, spot, sd), k$spot, k$sd)))
    keep <- strike %in% use & m$result %in% c("yes", "no")
    tibble(event = e$event[i], close = e$close[i], ticker = m$ticker[keep], strike = strike[keep], won = as.numeric(m$result[keep] == "yes"))
  }))
  if (!nrow(want)) { arrow::write_parquet(tibble(), file); next }
  path <- sprintf("markets/%s/candlesticks?start_ts=%.0f&end_ts=%.0f&period_interval=1", want$ticker, want$close - 3600, want$close)
  bodies <- fetch(paste0(kalshi_url, "series/KXBTCD/", path), rate, ok("candlesticks"), steady = TRUE)
  empty <- which(vapply(bodies, function(b) !NROW(parse_candles(b)), TRUE))
  if (length(empty)) bodies[empty] <- fetch(paste0(kalshi_url, "historical/", path[empty]), rate, ok("candlesticks"), steady = TRUE)
  d <- bind_rows(lapply(seq_along(bodies), function(i) { x <- parse_candles(bodies[i]); if (is.null(x)) NULL else tibble(want[i, ], x) }))
  arrow::write_parquet(d, paste0(file, ".tmp")); file.rename(paste0(file, ".tmp"), file)
  cat(sprintf("%s group %d of %d: %d events, %d strikes, %d quotes\n", format(Sys.time(), "%H:%M:%S"), g, length(groups), n_distinct(d$event), nrow(want), nrow(d)))
}
cat("up to date\n")
