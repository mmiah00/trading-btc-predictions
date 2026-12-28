#!/usr/bin/env Rscript
# Fits the prediction model on all downloaded history and saves it for predict.R. Rerun about once a month,
# after research/history/update.R. Needs trust.rds from research/model/trust.R.     Rscript research/model/fit.R [folder]
source("research/model/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); end <- max(m$start) + 60
b <- vol_basics(m, checkpoints(m, load_hours(m, load_settlements(dir)) |> filter(close <= end)))
season <- vol_season(b, end); x <- vol_features(b, season)
# The weekend correction is fitted on forecasts the model made for months it had not seen (from e5.R).
past <- readRDS(file.path(dir, "volatility_forecasts.rds")); past$var <- past[[model_settings$vol]]
calibration <- fit_calibration(past)
# How much to trust the model against Kalshi's prices, from research/model/trust.R.
trust_file <- file.path(dir, "trust.rds"); if (!file.exists(trust_file)) stop("run research/model/trust.R first")
trust <- readRDS(trust_file)
# Version 2 added the weekend correction; version 3 the trust weight and skipping strikes near Kalshi's center;
# version 4 the relayed index as the center and skipping hours with a scheduled release (both in predict.R);
# version 5 one contract per trade at $25 instead of quarter Kelly (model_settings$fixed, Decision 73);
# version 6 Kalshi's fee as charged, rounded up to $0.0001 instead of to the cent (research/fees.R).
saveRDS(list(season = season, vol = vol_fit(x, b$d, seq_len(nrow(b$d))), calibration = calibration, trust = trust$w, fitted_to = end, version = 6), file.path(dir, "model.rds"))
cat(sprintf("trust in the model against Kalshi's price: %.2f (fitted on %s to %s)\n", trust$w, trust$from, trust$to))
print(calibration[calibration$type == "weekend", ], row.names = FALSE)
cat("model saved, fitted on data to", format(as.POSIXct(end, origin = "1970-01-01", tz = "UTC")), "UTC\n")
