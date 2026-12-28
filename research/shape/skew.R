#!/usr/bin/env Rscript
# Tests a lopsided (skewed) shape for where BTC settles: registry row sh_skew. Each month's skew is fitted on earlier
# months only, on top of the current width and weekend tail correction (research/model/calibrate.R).
#   Rscript research/shape/skew.R [folder] [--final]
# --final scores November 2026 once, only after a pass on earlier months. It needs November's forecasts from
# research/volatility/e5.R --final. Log the run in research/registry/holdout.csv, pass or fail.
source("research/model/functions.R"); source("research/shape/functions.R"); o <- skew_settings; mo <- model_settings
args <- commandArgs(trailingOnly = TRUE); final <- "--final" %in% args; args <- setdiff(args, "--final")
dir <- if (length(args)) args[1] else file.path("data", "history")
holdout <- as.numeric(as.POSIXct(o$holdout, tz = "UTC")); confirm_end <- as.numeric(as.POSIXct(o$confirm_end, tz = "UTC"))
fmt <- function(x) sprintf("%+.4f (%+.4f to %+.4f)", x[1], x[2], x[3])
utc <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%b %d, %Y")
d <- readRDS(file.path(dir, "calibrated_forecasts.rds")); d <- d[d$close < holdout, ]

report <- function(w, res) {
  r <- tibble(minutes_left = as.numeric(rownames(res$by_horizon)),
              g = round(as.vector(tapply(w$g, w$left, mean)[rownames(res$by_horizon)]), 3),
              g_lowest = round(as.vector(tapply(w$g, w$left, min)[rownames(res$by_horizon)]), 3),
              g_highest = round(as.vector(tapply(w$g, w$left, max)[rownames(res$by_horizon)]), 3),
              gain = apply(res$by_horizon, 1, fmt)) |> arrange(-minutes_left)
  cat("g: 1 is symmetric; below 1 a longer lower tail, above 1 a longer upper tail (lowest and highest of the monthly fits).\n")
  cat("gain: settlement log score with the skew minus without, above 0 is better (95% interval, resampling whole weeks).\n\n")
  print(as.data.frame(r), row.names = FALSE)
  cat(sprintf("\nAll hours: gain %s.\n", fmt(res$all)))
  cat("\nShare of settlements more than this many widths above or below the center: seen, and what each shape says.\n")
  print(as.data.frame(mutate(tail_table(w, o), across(-widths, ~ round(.x, 4)))), row.names = FALSE)
}

if (!final) {
  w <- walk_skew(d, o); g <- skew_gain(w)
  cat(sprintf("Test period: %d hours, %s to %s.\n", n_distinct(w$close), utc(min(w$close)), utc(max(w$close))))
  report(w, g)
  pass <- skew_verdict(g)
  cat("\nPass rule: the pooled interval above 0, and the estimate above 0 at every horizon.\n")
  cat(if (pass) "Verdict: PASSED. Confirm once on November (--final, after research/volatility/e5.R --final) and log it in research/registry/holdout.csv.\n"
      else "Verdict: rejected. The symmetric shape stays.\n")
  saveRDS(w, file.path(dir, "skew_forecasts.rds"))
} else {
  # November: the weekend correction and the skew are fitted on every hour before November, then scored once.
  f <- file.path(dir, "volatility_forecasts_final.rds")
  if (!file.exists(f)) stop("November's forecasts are missing: run research/volatility/e5.R --final first")
  v <- readRDS(file.path(dir, "volatility_forecasts.rds")); v$var <- v[[mo$vol]]; v <- v[v$close < holdout, ]
  nov <- readRDS(f); nov$var <- nov[[mo$vol]]; nov <- nov[nov$close >= holdout & nov$close < confirm_end, ]
  k <- calibration_for(fit_calibration(v), nov$left, nov$close); nov$scale <- k[, "scale"]; nov$nu <- k[, "nu"]
  nov$g <- fit_skew(d, o)[as.character(nov$left)]
  g <- skew_gain(nov)
  cat(sprintf("FINAL CHECK on November: %d hours, %s to %s.\n", n_distinct(nov$close), utc(min(nov$close)), utc(max(nov$close))))
  report(nov, g)
  cat(sprintf("\nConfirmation rule: the pooled gain above 0. Result: %s.\n", if (g$all[["mean"]] > 0) "CONFIRMED" else "not confirmed"))
  cat("Log this run in research/registry/holdout.csv now, whatever the result.\n")
}
