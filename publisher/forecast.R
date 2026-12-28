#!/usr/bin/env Rscript
# The model's forecast for the coming hour, for the dashboard's live publisher (dashboard-build-plan.md, milestone 7).
# Runs every 5 minutes on the server (where-btc-forecast.timer), from 60 to 5 minutes before each hour. It reads the same
# model, candles and relayed index as predict.R, writes the forecast to <state>/forecast.json for the publisher, which
# scales it second by second until the next one, and logs it to <state>/forecast_log.csv for the calibration report.
# It never trades and changes nothing paper trading uses.
#   Rscript publisher/forecast.R
#   FORECAST_NOW=2026-12-27T15:05:25Z Rscript publisher/forecast.R    replays a past moment (the recorder files must cover it)
source("research/history/sources.R"); source("research/model/functions.R"); source("research/calendar/calendar.R"); source("publisher/functions.R")
o <- model_settings; p <- publisher_settings
at <- Sys.getenv("FORECAST_NOW")
now <- if (nzchar(at)) as.numeric(as.POSIXct(at, format = "%Y-%m-%dT%H:%M:%SZ", tz = "UTC")) else as.numeric(Sys.time())
if (!is.finite(now)) stop("FORECAST_NOW must look like 2026-12-27T15:05:25Z")
close <- ceiling(now / 3600) * 3600; last <- floor(now / 60) * 60 - 60
if ((close - last - 60) / 60 < 5) { cat("Nothing to do: the model covers 5 to 60 minutes before settlement.\n"); quit(status = 0) }
model <- readRDS(file.path("data", "history", "model.rds"))
dir.create(p$state, showWarnings = FALSE, recursive = TRUE)

# The minute that just ended can take a few seconds to appear, so wait for it rather than use an older one.
for (try in 1:4) {
  m <- build_minutes(recent_candles("coinbase", last, file.path(p$state, "candles_coinbase.rds")),
                     recent_candles("bitstamp", last, file.path(p$state, "candles_bitstamp.rds")))
  if (max(m$start) >= last || try == 4 || nzchar(at)) break
  Sys.sleep(10)
}
if (last - max(m$start) > 120) stop("recent BTC prices are missing; the publisher keeps the last forecast")
if (round((close - (max(m$start) + 60)) / 60) > 60) stop("the last minute's prices haven't arrived; the publisher keeps the last forecast")

rel <- load_releases(); release <- rel$release[rel$time >= close - 3600 & rel$time < close]
f <- forecast_params(model, m, close, now, release)
write_atomic(to_json(f), file.path(p$state, "forecast.json"))

# The center as predict.R takes it, so each logged forecast can be scored once the hour settles.
relay <- relay_at(now)
center <- if (is.null(relay)) tail(m$price[is.finite(m$price)], 1) else relay$value
ny <- as.POSIXlt(as.POSIXct(close, origin = "1970-01-01", tz = "America/New_York"))
event <- sprintf("KXBTCD-%02d%s%02d%02d", ny$year %% 100, toupper(month.abb[ny$mon + 1]), ny$mday, ny$hour)
row <- data.frame(made = round(now), event, close, left = f$left, center = round(center, 2), center_source = if (is.null(relay)) "exchanges" else "relay",
                  variance = signif(f$variance, 6), scale = round(f$scale, 4), nu = round(f$nu, 3), version = f$modelVersion, release = f$release)
log_file <- file.path(p$state, "forecast_log.csv")
write.table(row, log_file, append = file.exists(log_file), sep = ",", row.names = FALSE, col.names = !file.exists(log_file))
cat(sprintf("%s, %d minutes left: width %s (%.3f%% of the price%s)%s.\n", event, f$left,
            sprintf("$%.0f", center * sqrt(f$variance) * f$scale), 100 * sqrt(f$variance) * f$scale,
            if (f$nu < o$nu - 0.01) ", weekend tails" else "", if (length(release)) paste0("; release hour: ", f$release) else ""))
