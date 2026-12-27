#!/usr/bin/env Rscript
# Does our volatility forecast know anything Kalshi's prices don't?
#   Rscript research/market_test/report.R [folder] [--corrected]
# --corrected uses the forecasts with the weekend correction, from research/model/calibrate.R.
source("research/market_test/functions.R")
args <- commandArgs(trailingOnly = TRUE); corrected <- "--corrected" %in% args; args <- setdiff(args, "--corrected")
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- test_settings
show <- function(d) print(as.data.frame(d), row.names = FALSE)
ci <- function(x, event, k = 1, f = "%+.4f (%+.4f to %+.4f)") { v <- by_event(x, event) * k; sprintf(f, v[1], v[2], v[3]) }
candles <- bind_rows(lapply(list.files(file.path(dir, "kalshi_candles"), "\\.parquet$", full.names = TRUE), arrow::read_parquet))
f <- if (corrected) readRDS(file.path(dir, "calibrated_forecasts.rds")) |> mutate(var = .data[[o$model]] * scale^2) else readRDS(file.path(dir, "volatility_forecasts.rds")) |> mutate(var = .data[[o$model]])
d <- add_blend(build_tests(candles, f))
saveRDS(d, file.path(dir, if (corrected) "market_test_corrected.rds" else "market_test.rds"))
cat(sprintf("%d of %d sampled events, %d strike prices. Forecast: %s%s\n", n_distinct(d$event), o$events, nrow(d), o$model, if (corrected) ", with the weekend correction" else ""))

e <- d |> distinct(event, close, left, spot, center, actual, var, var_market)
ql <- function(a, f) { r <- a / f; r - log(r) - 1 }
cat("\n1. Volatility: whose forecast of actual variance is closer? (qlike, lower is better; ours_minus_kalshi below 0 favors us)\n",
    "bias: actual over forecast variance. center_gap_bp: Kalshi's center against our BTC price, typical size.\n", sep = "")
show(e |> group_by(left) |> summarise(events = n(), ours = round(mean(ql(actual, var)), 3), kalshi = round(mean(ql(actual, var_market)), 3),
  ours_minus_kalshi = ci(ql(actual, var) - ql(actual, var_market), event), bias_ours = round(sum(actual) / sum(var), 2),
  bias_kalshi = round(sum(actual) / sum(var_market), 2), center_gap_bp = round(median(abs(1e4 * (center / spot - 1))), 1)) |> arrange(-left))
cat("\n   Explaining actual log variance with both. A weight near 0 means that forecast adds nothing to the other.\n")
show(bind_rows(lapply(o$left, function(h) {
  x <- e[e$left == h & e$actual > 0, ]; b <- summary(lm(log(actual) ~ log(var) + log(var_market), x))$coefficients
  tibble(left = h, weight_ours = round(b[2, 1], 2), se_ours = round(b[2, 2], 2), weight_kalshi = round(b[3, 1], 2), se_kalshi = round(b[3, 2], 2))
})))

L <- function(p) log_loss(p, d$won)
d$base <- L(d$p_market)
cat("\n2. Probabilities: log loss, lower is better. Differences are from Kalshi's fitted curve; below 0 beats Kalshi.\n",
    "width: Kalshi's center with our volatility. model: our own center too.\n", sep = "")
show(d |> mutate(w = L(p_width) - base, m = L(p_model) - base) |> group_by(left, bucket) |>
  summarise(prices = n(), kalshi = round(mean(base), 4), width = ci(w, event), model = ci(m, event), .groups = "drop") |> arrange(-left, bucket))

cat("\n3. The edge test: weight on our forecast when blended with Kalshi's (0 = no edge). Whole sample, 95% interval over events.\n")
blend_weight <- function(x, draws = 200) {
  rows <- split(seq_len(nrow(x)), x$event); g <- function(i) fit_blend(x$won[i], x$p_width[i], x$p_market[i])[1:2]
  set.seed(1); b <- replicate(draws, g(unlist(rows[sample.int(length(rows), replace = TRUE)])))
  c(g(seq_len(nrow(x))), quantile(b[1, ], c(.025, .975)))
}
show(bind_rows(lapply(o$left, function(h) { v <- blend_weight(d[d$left == h, ]); tibble(left = h, ours = sprintf("%.2f (%.2f to %.2f)", v[1], v[3], v[4]), kalshi = round(v[2], 2)) })))
b <- d[!is.na(d$p_blend), ]
cat("\n   Blend fitted on earlier months only: log loss minus Kalshi's. To pass, this must be below 0, interval included.\n")
if (nrow(b)) show(b |> mutate(x = log_loss(p_blend, won) - base) |> group_by(left) |> summarise(events = n_distinct(event), change = ci(x, event), average_weight = round(mean(a), 2)) |> arrange(-left))

cat(sprintf("\n4. Pretend trades: cents per contract after fees, held to settlement, when the edge looks bigger than %.0f cent\n", 100 * o$buffer))
one <- function(x, name, delay) {
  x$pnl <- trade(x, x[[name]], delay); t <- x[!is.na(x$pnl), ]
  if (n_distinct(t$event) < 20) return(NULL)
  t |> group_by(left) |> summarise(using = name, minutes_late = delay, trades = n(), events = n_distinct(event), cents = ci(pnl, event, 100, "%+.2f (%+.2f to %+.2f)"))
}
show(bind_rows(lapply(c("p_width", "p_model", "p_blend"), function(n) bind_rows(one(if (n == "p_blend") b else d, n, 0), one(if (n == "p_blend") b else d, n, 1)))) |> arrange(using, -left, minutes_late))
