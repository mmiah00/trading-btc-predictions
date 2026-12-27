#!/usr/bin/env Rscript
# Fits the prediction model on all downloaded history and saves it for predict.R. Rerun about once a month,
# after research/history/update.R.     Rscript research/model/fit.R [folder]
source("research/model/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); end <- max(m$start) + 60
b <- vol_basics(m, checkpoints(m, load_hours(m, load_settlements(dir)) |> filter(close <= end)))
season <- vol_season(b, end); x <- vol_features(b, season)
# The weekend correction is fitted on forecasts the model made for months it had not seen (from e5.R).
past <- readRDS(file.path(dir, "volatility_forecasts.rds")); past$var <- past[[model_settings$vol]]
calibration <- fit_calibration(past)
saveRDS(list(season = season, vol = vol_fit(x, b$d, seq_len(nrow(b$d))), calibration = calibration, fitted_to = end, version = 2), file.path(dir, "model.rds"))
print(calibration[calibration$type == "weekend", ], row.names = FALSE)
cat("model saved, fitted on data to", format(as.POSIXct(end, origin = "1970-01-01", tz = "UTC")), "UTC\n")
