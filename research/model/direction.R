#!/usr/bin/env Rscript
# E7: can anything we measure predict which way BTC will go before settlement?
#   Rscript research/model/direction.R [folder]
source("research/model/functions.R"); o <- model_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); m <- m[m$start < as.numeric(as.POSIXct(o$holdout, tz = "UTC")), ]
d <- readRDS(file.path(dir, "volatility_forecasts.rds")); d$var <- d[[o$vol]]
stopifnot(all.equal(m$price[d$now], d$spot))
x <- direction_inputs(m, d)
groups <- list(trend = grep("^ret", colnames(x), value = TRUE), flow = grep("^flow", colnames(x), value = TRUE), high_low = c("high", "low"), gap = "gap", all = colnames(x))
base <- shifted_score(d, 0); later <- log(d$settle / m$price[pmin(d$now + 1, nrow(m))])
cat("Direction forecasts against \"BTC stays where it is\", tested on months the model had not seen.\n",
    "score_gain above 0 is better; passes: the whole 95% interval is above 0. right_way: how often BTC went the predicted way.\n",
    "corr_1min_late: correlation with the move starting a minute later. If it vanishes, the signal is only stale prices.\n", sep = "")
r <- bind_rows(lapply(names(groups), function(g) {
  s <- walk_direction(x, d, groups[[g]], o); gain <- shifted_score(d, s) - base
  bind_rows(lapply(sort(unique(d$left), decreasing = TRUE), function(h) {
    k <- d$left == h & !is.na(s); v <- by_week(gain[k], d$close[k]); move <- log(d$settle / d$spot)[k]
    tibble(inputs = g, left = h, hours = sum(k), score_gain = sprintf("%+.5f (%+.5f to %+.5f)", v[1], v[2], v[3]), passes = v[2] > 0,
           right_way = sprintf("%.1f%%", 100 * mean(sign(s[k]) == sign(move))), corr = round(cor(s[k], move / sqrt(d$var[k])), 3),
           corr_1min_late = round(cor(s[k], later[k] / sqrt(d$var[k]), use = "complete.obs"), 3), typical_shift = round(mean(abs(s[k])), 3))
  }))
}))
print(as.data.frame(r), row.names = FALSE)
s <- walk_direction(x, d, colnames(x), o); saveRDS(d |> mutate(shift = s), file.path(dir, "direction_forecasts.rds"))
cat("\ntypical_shift is in widths: 0.05 moves an even bet by about 2 cents. A trade near 50 cents needs about 0.06 or more to cover the fee and spread.\n")
