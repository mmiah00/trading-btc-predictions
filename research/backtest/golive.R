#!/usr/bin/env Rscript
# The go-live check (Decision 54): paper trading's rule on events it has never seen, the go-live stretch of Decision 72
# (events settling December 1 to 28, 2026). The definition and the pass rule below were fixed on December 29, 2026,
# before any result from the stretch was looked at, and are committed before step 4 runs.
#   Rscript research/backtest/golive.R forecasts    1. the model's forecasts for the stretch, fitted only on earlier data
#   Rscript research/backtest/download.R            2. Kalshi's one-minute quotes for those events
#   Rscript research/backtest/golive.R check        3. how complete the data is, without any results
#   Rscript research/backtest/golive.R --final      4. the check itself, once, logged in research/registry/holdout.csv
#
# The model is paper trading's (version 6), refitted without the stretch: the volatility model and its time-of-day
# pattern on data before December 1, the weekend correction on research/volatility/e5.R's forecasts (to November 1),
# and the trust weight from research/model/trust.R (fitted on February to October). It centers on the exchanges' price
# plus the gap to Kalshi's settlement index over the 90 days before December (center_offset), as paper trading centers
# on the index. Prices, decisions and scoring are the notebook's: research/backtest/functions.R, on quotes built as the
# market test builds them.
#
# PASS if the average profit per contract after fees, over every trade at both decision times (30 and 15 minutes
# before settlement), is above zero. That is Decision 54's "paper trades positive after fees on unseen events".
# The 95% interval (resampling events), each decision time apart, the hit rate against break-even, trades a minute
# late and the chances against Kalshi's are reported too but don't decide. One month is far below the plan's sample
# size for an edge (Section 11), so a pass shows the rule didn't lose on unseen events, not that it has an edge.
source("research/backtest/functions.R")
args <- commandArgs(trailingOnly = TRUE); step <- if (length(args)) args[1] else ""
dir <- file.path("data", "history"); out <- file.path("data", "backtest"); dir.create(out, showWarnings = FALSE)
o <- backtest_settings; from <- day_ts(o$golive_from); to <- day_ts(o$golive_to)
forecast_file <- file.path(out, "golive_forecasts.rds"); result_file <- file.path(out, "golive_results.rds")
holdout_file <- file.path("research", "registry", "holdout.csv"); test_id <- "golive_d54"
utc <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d %H:%M")

if (step == "forecasts") {
  m <- load_minutes(dir)
  if (max(m$start) + 60 < to) stop("BTC history ends before the stretch does: run research/history/update.R")
  hours <- load_hours(m, load_settlements(dir))
  d <- checkpoints(m, hours |> filter(close <= to))
  b <- vol_basics(m, d); season <- vol_season(b, from); x <- vol_features(b, season)
  fit <- vol_fit(x, b$d, which(b$d$close <= from))                  # nothing from the stretch
  te <- which(b$d$close > from & b$d$close <= to)
  v <- vol_apply(fit, x, b$d, te)[[model_settings$vol]]
  past <- readRDS(file.path(dir, "volatility_forecasts.rds")); past$var <- past[[model_settings$vol]]
  if (max(past$close) > from) stop("the weekend correction would see the stretch")
  cal <- calibration_for(fit_calibration(past), b$d$left[te], b$d$close[te])
  f <- tibble(b$d[te, c("close", "left", "spot", "actual", "settle", "official")], var = v * cal[, "scale"]^2, nu = cal[, "nu"])
  f <- f[is.finite(f$var) & is.finite(f$spot) & f$left %in% o$test_left, ]
  f$offset <- center_offset(f$close, hours); f$spot <- f$spot + f$offset    # measured before the stretch
  saveRDS(f, forecast_file)
  cat(sprintf("%d forecasts for %d hours, %s to %s UTC; volatility model fitted on data to %s UTC; center moved %+.2f dollars\n",
              nrow(f), n_distinct(f$close), utc(min(f$close)), utc(max(f$close)), utc(from), f$offset[1]))
  quit(status = 0)
}

if (!file.exists(forecast_file)) stop("run: Rscript research/backtest/golive.R forecasts")
f <- readRDS(forecast_file)
files <- list.files(file.path(out, "golive_candles"), "\\.parquet$", full.names = TRUE)
if (!length(files)) stop("run: Rscript research/backtest/download.R")
candles <- bind_rows(lapply(files, arrow::read_parquet))
ts <- test_settings; ts$left <- o$test_left
trust <- readRDS(file.path(dir, "trust.rds"))
if (trust$to >= substr(o$golive_from, 1, 7)) stop("the trust weight was fitted on the stretch")

if (step == "check") {
  # Coverage only: which hours have quotes and a usable ladder. Nothing here reads a settlement.
  events <- load_settlements(dir) |> filter(close > from, close <= to, startsWith(event, "KXBTCD-")) |> distinct(close, .keep_all = TRUE)
  q <- candles |> select(-won)
  cat(sprintf("Hours in the stretch: %d. With a forecast: %d. With Kalshi quotes: %d.\n", nrow(events), n_distinct(f$close), n_distinct(q$close)))
  usable <- build_tests(candles, f, ts) |> group_by(left) |> summarise(hours_tested = n_distinct(close), strikes = n())
  have <- bind_rows(lapply(o$test_left, function(h) {
    at <- q |> filter(end <= close - 60 * h, end > close - 60 * h - 180) |> distinct(event, close)
    tibble(left = h, hours_with_quotes = nrow(at))
  })) |> left_join(usable, by = "left")
  cat("hours_tested: quotes that could be fitted and weren't crossed across strikes, as in the market test.\n")
  print(as.data.frame(have), row.names = FALSE)
  missing <- setdiff(events$close, q$close)
  if (length(missing)) cat("Hours without quotes:", paste(head(utc(missing), 20), collapse = ", "), if (length(missing) > 20) "..." else "", "\n")
  quit(status = 0)
}

if (step != "--final") stop("usage: golive.R forecasts | check | --final")
used <- if (file.exists(holdout_file)) read.csv(holdout_file) else data.frame(test = character())
if (test_id %in% used$test) stop("the go-live check has already used this stretch (", holdout_file, "); show its saved results instead")

d <- build_tests(candles, f, ts)
d$w <- trust$w
t <- paper_rule(d)
d$kalshi <- (coalesce(d$bid, 0) + coalesce(d$ask, 1)) / 2; d$model <- d$p_model; d$trusted <- d$kalshi + d$w * (d$model - d$kalshi)
x <- d[d$left %in% o$left, ]
all <- trade_summary(t)
pass <- isTRUE(all$cents > 0)
r <- list(made = Sys.time(), from = o$golive_from, to = o$golive_to, w = trust$w, hours = n_distinct(d$close), tests = d, trades = t,
          summary = all, by_left = summarise_by(t, left), by_band = summarise_by(t, left, band), by_side = summarise_by(t, left, side),
          probs = compare_probs(x, c("kalshi", "model", "trusted")), by_bucket = x |> group_by(bucket) |> group_modify(~ compare_probs(.x, c("kalshi", "model"))) |> ungroup(),
          reliability_model = reliability(x$model, x$won, x$event), reliability_kalshi = reliability(x$kalshi, x$won, x$event), pass = pass)
saveRDS(r, result_file)
verdict <- sprintf("%s: %+.2f cents per contract after fees (%+.2f to %+.2f) on %d trades in %d hours; hit rate %.1f%% against break-even %.1f%%",
                   if (pass) "PASS" else "FAIL", all$cents, all$cents_low, all$cents_high, all$trades, r$hours, 100 * all$hit_rate, 100 * all$breakeven)
row <- data.frame(date = format(Sys.Date()), test = test_id, stretch = "go-live", period = paste(o$golive_from, "to 2026-12-28"), result = verdict)
write.table(row, holdout_file, append = TRUE, sep = ",", row.names = FALSE, col.names = FALSE, qmethod = "double")
cat(verdict, "\nSaved to", result_file, "and logged in", holdout_file, "\n")
