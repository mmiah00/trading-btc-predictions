#!/usr/bin/env Rscript
# Downloads past Coinbase order flow for the sampled hours. Safe to stop and rerun. Takes about an hour.
#   Rscript research/model/flow_download.R [folder]
source("research/history/sources.R"); source("research/model/flow_functions.R"); o <- flow_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
out <- file.path(dir, "coinbase_flow"); dir.create(out, showWarnings = FALSE)
closes <- sample_hours(readRDS(file.path(dir, "volatility_forecasts.rds"))$close)
get <- function(after) lapply(fetch(trades_url(after), o$per_sec, trades_ok, steady = TRUE), parse_trades)
map_file <- file.path(out, "map.rds")
if (!file.exists(map_file)) {   # one trade per two million, to know roughly when each number happened
  ids <- seq(5.6e8, 1.202e9, by = 2e6)
  saveRDS(do.call(rbind, lapply(fetch(trades_url(ids, 1), o$per_sec, trades_ok, steady = TRUE), function(b) parse_trades(b)[1, c("id", "t")])), map_file)
}
map <- readRDS(map_file); groups <- split(closes, ceiling(seq_along(closes) / 100))
for (g in seq_along(groups)) {
  file <- file.path(out, sprintf("group_%03d.parquet", g)); if (file.exists(file)) next
  at <- groups[[g]] - 60 * o$left; asked <- 0
  p <- trades_before(at, 60 * o$minutes, map, function(a) { asked <<- asked + length(a); get(a) })
  d <- do.call(rbind, lapply(seq_along(p), function(i) cbind(close = groups[[g]][i], flow_minutes(p[[i]], at[i], o$minutes))))
  arrow::write_parquet(d, paste0(file, ".tmp")); file.rename(paste0(file, ".tmp"), file)
  cat(sprintf("%s group %d of %d: %d trades, %d requests\n", format(Sys.time(), "%H:%M:%S"), g, length(groups), sum(d$trades), asked))
}
cat("up to date\n")
