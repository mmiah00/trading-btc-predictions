#!/usr/bin/env Rscript
# Which 60 index prints decide a KXBTCD event? For every settled event we fully recorded,
# compares Kalshi's official settlement value with the average under both conventions:
#   start_included: prints at T-60s ... T-1s      end_included: prints at T-59s ... T
#   Rscript research/settlement_window.R [parquet_dir]
suppressMessages({ library(dplyr); library(bit64) })
source("research/load.R")
args <- commandArgs(trailingOnly = TRUE)
dir <- if (length(args)) args[1] else file.path("data", "parquet")

idx <- open_data("kalshi_index", dir) |> select(source_ts_ms, value) |> collect() |>
  mutate(s = as.numeric(source_ts_ms) / 1000) |> distinct(s, .keep_all = TRUE)
events <- open_data("kalshi_market", dir) |> distinct(event_ticker, close_ts) |> collect() |>
  mutate(close = as.numeric(close_ts)) |> distinct(event_ticker, close) |>
  filter(close >= min(idx$s) + 60, close <= max(idx$s)) |> arrange(close)
if (!nrow(events)) { cat("No recorded event has settled yet.\n"); quit(status = 0) }

official <- function(ev) {
  Sys.sleep(0.2)
  u <- paste0("https://external-api-read.kalshi.com/trade-api/v2/markets?limit=1000&event_ticker=", ev)
  v <- tryCatch(unique(jsonlite::fromJSON(u)$markets$expiration_value), error = function(e) NULL)
  v <- suppressWarnings(as.numeric(v))
  if (length(v) == 1) v else NA_real_
}
avg <- function(from, to) {
  v <- idx$value[idx$s >= from & idx$s <= to]
  if (length(v) == 60) mean(v) else NA_real_  # skip windows with missing prints
}
out <- events |> rowwise() |>
  mutate(official = official(event_ticker), start_included = avg(close - 60, close - 1), end_included = avg(close - 59, close)) |>
  ungroup()
print(as.data.frame(out |> transmute(event_ticker, official = sprintf("%.2f", official), start_included = sprintf("%.4f", start_included),
                                     end_included = sprintf("%.4f", end_included))), row.names = FALSE)
ok <- filter(out, !is.na(official), !is.na(start_included), !is.na(end_included))
hit <- function(x) sum(abs(round(x, 2) - ok$official) < 0.011)
cat(sprintf("\nEvents compared: %d. Matches to the cent: start_included %d, end_included %d\n", nrow(ok), hit(ok$start_included), hit(ok$end_included)))
