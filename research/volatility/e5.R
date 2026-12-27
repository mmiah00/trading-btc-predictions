#!/usr/bin/env Rscript
# E5: compares volatility forecasts, including whether trading volume adds anything.
#   Rscript research/volatility/e5.R [folder] [--final]
# Results stop at `holdout`. Use --final once, after the choice of model is settled, to see the confirmation stretch
# (November 2026; research/registry/holdout.csv). Log the run there. Later data is kept for go-live decisions.
source("research/history/history.R"); source("research/volatility/functions.R")
holdout <- as.POSIXct("2026-11-01", tz = "UTC"); confirm_end <- as.POSIXct("2026-12-01", tz = "UTC")
args <- commandArgs(trailingOnly = TRUE); final <- "--final" %in% args; args <- setdiff(args, "--final")
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- vol_settings
m <- load_minutes(dir)
m <- m[m$start < as.numeric(if (final) confirm_end else holdout), ]
f <- forecast_all(m, checkpoints(m, load_hours(m, load_settlements(dir)) |> filter(close <= max(m$start) + 60)), o)
f <- f[complete.cases(f[, c(models, "actual", "spot", "settle")]) & f$actual > 0, ]   # the same hours for every model
if (final) f <- f[f$close > as.numeric(holdout), ]
saveRDS(f, file.path(dir, if (final) "volatility_forecasts_final.rds" else "volatility_forecasts.rds"))
show <- function(d) print(as.data.frame(d), row.names = FALSE)
utc <- function(t) as.POSIXct(t, origin = "1970-01-01", tz = "UTC")
cat(sprintf("%s: %d hours, %s to %s\n", if (final) "FINAL CHECK" else "Test period", n_distinct(f$close), utc(min(f$close)), utc(max(f$close))))

q <- sapply(models, function(v) qlike(f$actual, f[[v]]))
sc <- sapply(models, function(v) log_score(f$settle, f$spot, f[[v]], o$nu))
z <- sapply(models, function(v) log(f$settle / f$spot) / sqrt(f[[v]]))
cat("\nBy minutes left. qlike: forecast error, lower is better. score: settlement log score, higher is better.\n",
    "bias: actual over forecast variance, 1 is right. z_sd: 1 is right. beyond_2: share of settlements over 2 widths away.\n", sep = "")
show(bind_rows(lapply(models, function(v) tibble(left = f$left, model = v, q = q[, v], s = sc[, v], a = f$actual, p = f[[v]], z = z[, v]))) |>
  mutate(model = factor(model, models)) |> group_by(left, model) |>
  summarise(qlike = round(mean(q), 4), score = round(mean(s), 4), bias = round(sum(a) / sum(p), 3), z_sd = round(sd(z), 3),
            beyond_2 = round(mean(abs(z) > 2), 3), .groups = "drop") |> arrange(-left, model))

compare <- function(new, old, d = rep(TRUE, nrow(f))) bind_rows(lapply(o$left, function(h) {
  k <- d & f$left == h
  a <- by_week(q[k, new] - q[k, old], f$close[k]); b <- by_week(sc[k, new] - sc[k, old], f$close[k])
  tibble(new, old, left = h, qlike_change = sprintf("%+.4f (%+.4f to %+.4f)", a[1], a[2], a[3]), score_change = sprintf("%+.4f (%+.4f to %+.4f)", b[1], b[2], b[3]),
         better = a[3] < 0 && b[2] > 0)
}))
cat("\nHead to head, with 95% intervals. better: improves BOTH measures beyond doubt, the rule for keeping it.\n")
show(bind_rows(compare("har", "ewma"), compare("har_season", "har"), compare("har_volume", "har_season"), compare("volume_clock", "har_season")))

cat("\nForecast error (qlike) by year, averaged over minutes left\n")
show(data.frame(year = format(utc(f$close - 1), "%Y"), q) |> group_by(year) |> summarise(across(everything(), ~ round(mean(.x), 4))))
k <- !is.na(f$official)
cat(sprintf("\nSettlement score against Kalshi's official values (%d hours)\n", n_distinct(f$close[k])))
so <- sapply(models, function(v) log_score(f$official[k], f$spot[k], f[[v]][k], o$nu))
show(data.frame(left = f$left[k], so) |> group_by(left) |> summarise(across(everything(), ~ round(mean(.x), 4))) |> arrange(-left))
