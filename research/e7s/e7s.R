#!/usr/bin/env Rscript
# Experiment E7-S: do order flow, book imbalance, and the exchanges' own prices predict the index 1 to 60 seconds ahead?
#   Rscript research/e7s/e7s.R [parquet_dir] [--final]
# Recordings before 2026-12-28 only build and check the code. The test is evaluated on 2026-12-28 to 2027-01-10
# and gives a verdict once those days are recorded. --final scores the held-out week (2027-01-11 to 2027-01-17):
# run it once, after the evaluation, and change nothing because of it. Days are cached in data/e7s.
source("research/e7s/functions.R"); o <- e7s_settings; options(width = 150)
args <- commandArgs(trailingOnly = TRUE); final <- "--final" %in% args; args <- setdiff(args, "--final")
dir <- if (length(args)) args[1] else file.path("data", "parquet")
d <- build_e7s(dir, file.path("data", "e7s"), o); g <- e7s_groups(o)
day <- floor(d$time / o$block); start <- utc(o$test_from) / o$block
eval_days <- start + seq_len(o$test_days) - 1; held_days <- max(eval_days) + seq_len(o$holdout_days)
when <- function(x) format(as.POSIXct(x, origin = "1970-01-01", tz = "UTC"), "%b %d %H:%M UTC")

if (!any(day >= start)) {
  test <- day > min(day); verdict <- FALSE
  cat("DEVELOPMENT DATA: all recordings are from before the test starts on", o$test_from, "\b.",
      "This checks the code; it is not the E7-S test.\nEach day is predicted from the days before it.\n")
} else {
  use <- if (final) held_days else eval_days; test <- day %in% use; have <- length(unique(day[test]))
  verdict <- have == length(use) && max(d$time) >= (max(use) + 1) * o$block - 60
  cat(if (final) "HELD-OUT WEEK: use once." else "E7-S evaluation.", sprintf("%d of %d days recorded so far.", have, length(use)),
      if (!verdict) "No verdict until all are in." else "", "\n")
  if (!have) quit(status = 0)
}

# Data checks: nothing here looks at whether anything predicts.
ok_all <- complete.cases(d[, g$all])
cat(sprintf("\nRecorded %s to %s: %.1f hours, %.0f%% of seconds with every input. Fresh exchanges per second: median %d (of 7).\n",
            when(min(d$time)), when(max(d$time)), nrow(d) / 3600, 100 * mean(ok_all), median(d$venues)))
x <- load_e7s(dir, max(d$time) - 3600, max(d$time))
cat(sprintf("The index arrives %.2f s after its own timestamp (median; 95%% within %.2f s).\n", median(x$known$t - x$known$src), quantile(x$known$t - x$known$src, .95)))
fresh <- sapply(x$quotes, function(q) { u <- seq(max(d$time) - 3600, max(d$time), by = 1); j <- findInterval(u, q$t); mean(j > 0 & u - q$t[pmax(j, 1)] <= o$stale) })
trades <- table(factor(x$trades$exchange, venues))
cat("Last hour by exchange (share of seconds with a fresh quote, trades with a side):\n")
print(data.frame(exchange = venues, fresh_quote = sprintf("%.0f%%", 100 * fresh), trades = as.integer(trades)), row.names = FALSE)

# The test. Every model is scored on the same seconds. R^2 is in percent of the variance of the index's move.
pct <- function(v) sprintf("%+.2f%% (%+.2f to %+.2f)", 100 * v[1], 100 * v[2], 100 * v[3])
flowish <- c("flow", "depth", "flow_depth")
out <- list()
for (k in o$horizons) {
  for (late in c(FALSE, TRUE)) {
    sfx <- if (late) "_late" else ""; y <- d[[paste0("y_", k)]]   # the same moves either way
    rows <- complete.cases(d[, paste0(g$all, sfx)]) & !is.na(y); dd <- d[rows, ]; yy <- y[rows]; tt <- test[rows]
    fit <- function(cols) walk_e7s(dd, paste0(cols, sfx), yy, tt, o)
    p_lead <- fit(g$lead); k_ok <- !is.na(p_lead)
    for (n in names(g)) {
      p <- if (n == "lead") p_lead else fit(g[[n]]); s <- score_r2(yy[k_ok], p[k_ok], dd$time[k_ok], o = o)
      gain <- if (n %in% c(flowish, "all")) {
        q <- if (n == "all") p else fit(c(g$lead, g[[n]])); score_r2(yy[k_ok], q[k_ok], dd$time[k_ok], ref = p_lead[k_ok], o = o)
      } else c(NA, NA, NA)
      out[[length(out) + 1]] <- tibble(seconds = k, late, inputs = n, seconds_scored = sum(k_ok), r2 = pct(s), above_zero = s[2] > 0,
                                       gain_over_lead = if (is.na(gain[1])) "" else pct(gain), gain_above_zero = !is.na(gain[1]) && gain[2] > 0)
    }
  }
}
r <- bind_rows(out)
cat("\nOut-of-sample R^2 against predicting no change, with 95% intervals from resampling whole hours.",
    "\ngain_over_lead: what the order-flow inputs add to s_lead and s_gap, which mostly measure the index's relay delay.\n")
for (late in c(FALSE, TRUE)) {
  cat(if (late) "\nThe same moves predicted from inputs 1 second older (what is left for a slower system):\n" else sprintf("\nWith data %.1f seconds old:\n", o$delay))
  v <- r[r$late == late, ]; mark <- function(x) ifelse(x, "yes", "")
  print(data.frame(seconds = v$seconds, inputs = v$inputs, r2 = v$r2, above_0 = mark(v$above_zero), gain_over_lead = v$gain_over_lead, gain_above_0 = mark(v$gain_above_zero)), row.names = FALSE)
}
if (verdict) {
  main <- r[!r$late, ]
  cat("\nVerdict for", if (final) "the held-out week" else "the evaluation", "(the settlement-score part of the pass rule is separate):\n")
  for (n in c("lead", flowish)) cat(sprintf("  %-10s %s\n", n, if (any(main$above_zero[main$inputs == n] & (n == "lead" | main$gain_above_zero[main$inputs == n]))) "passes at some horizon" else "does not pass"))
} else cat("\nNo verdict: these are", if (any(day >= start)) "partial results." else "development results, and the test has not started.", "\n")
saveRDS(r, file.path("data", "e7s", paste0("results_", o$version, if (final) "_final" else "", ".rds")))
