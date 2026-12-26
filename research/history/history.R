# Loads the BTC history downloaded by update.R (evaluation track A in docs/COMPLETE-PLAN.md).
#   source("research/history/history.R")
#   m <- load_minutes()        # one row per minute
#   h <- load_hours(m)         # one row per hourly settlement
suppressMessages(library(dplyr))

# One row per minute, with no missing rows: minutes without data are NA.
# `start` is when the minute begins, so NOTHING in a row is known before start + 60.
# price is the average of the two exchanges' closes, and avg is our estimate of the mean price during the minute.
load_minutes <- function(dir = file.path("data", "history")) {
  one <- function(x) {
    d <- bind_rows(lapply(list.files(file.path(dir, "candles", paste0("exchange=", x)), "\\.parquet$", full.names = TRUE), arrow::read_parquet))
    if (!nrow(d)) stop("no ", x, " candles in ", dir, "; run research/history/update.R")
    # Bitstamp repeats the last price in minutes with no trades. That is not a price observation.
    d <- d[d$volume > 0, ]
    d$avg <- (d$open + d$high + d$low + d$close) / 4
    d
  }
  build_minutes(one("coinbase"), one("bitstamp"))
}

build_minutes <- function(cb, bs) {
  t <- seq(min(cb$start, bs$start), max(cb$start, bs$start), by = 60)
  i <- match(t, cb$start); j <- match(t, bs$start)
  both <- function(a, b) rowMeans(cbind(a, b), na.rm = TRUE) |> (\(x) ifelse(is.nan(x), NA, x))()
  tibble(start = t, coinbase = cb$close[i], bitstamp = bs$close[j], price = both(cb$close[i], bs$close[j]),
         cb_avg = cb$avg[i], bs_avg = bs$avg[j], avg = both(cb$avg[i], bs$avg[j]),
         high = cb$high[i], low = cb$low[i], cb_volume = coalesce(cb$volume[i], 0), bs_volume = coalesce(bs$volume[j], 0))
}

load_settlements <- function(dir = file.path("data", "history")) arrow::read_parquet(file.path(dir, "settlements.parquet"))

# One row per hour. settle is Kalshi's official value where an event existed (official = TRUE),
# otherwise our estimate: the mean price during the minute before the close.
load_hours <- function(minutes, settlements = load_settlements()) {
  last <- minutes |> filter(start %% 3600 == 3540) |> transmute(close = start + 60, estimate = avg)
  s <- settlements |> filter(close %% 3600 == 0) |> distinct(close, .keep_all = TRUE)
  full_join(last, s, by = "close") |> arrange(close) |>
    mutate(official = !is.na(value), settle = coalesce(value, estimate))
}
