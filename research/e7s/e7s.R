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
checkpoint <- test & (3600 - d$time %% 3600) %in% unlist(o$checkpoints)   # seconds the settlement part uses
out <- list(); keep <- list()
for (k in o$horizons) {
  for (late in c(FALSE, TRUE)) {
    sfx <- if (late) "_late" else ""; y <- d[[paste0("y_", k)]]   # the same moves either way
    rows <- complete.cases(d[, paste0(g$all, sfx)]); dd <- d[rows, ]; yy <- y[rows]; tt <- test[rows]
    fit <- function(cols) walk_e7s(dd, paste0(cols, sfx), yy, tt, o)
    p_lead <- fit(g$lead); k_ok <- !is.na(p_lead) & !is.na(yy)
    for (n in names(g)) {
      p <- if (n == "lead") p_lead else fit(g[[n]]); s <- score_r2(yy[k_ok], p[k_ok], dd$time[k_ok], o = o)
      q <- if (n %in% flowish) fit(c(g$lead, g[[n]])) else if (n == "all") p else NULL   # with s_lead and s_gap included
      gain <- if (is.null(q)) c(NA, NA, NA) else score_r2(yy[k_ok], q[k_ok], dd$time[k_ok], ref = p_lead[k_ok], o = o)
      out[[length(out) + 1]] <- tibble(seconds = k, late, inputs = n, seconds_scored = sum(k_ok), r2 = pct(s), above_zero = s[2] > 0,
                                       gain_over_lead = if (is.na(gain[1])) "" else pct(gain), gain_above_zero = !is.na(gain[1]) && gain[2] > 0)
      # Forecasts at the settlement checkpoints. Order-flow inputs are judged together with s_lead and s_gap.
      if (!late && n %in% c("lead", "all", flowish)) { f <- if (n == "lead") p else q; at <- checkpoint[rows] & !is.na(f)
        keep[[length(keep) + 1]] <- tibble(time = dd$time[at], model = n, h = k, d = f[at]) }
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
# The settlement-score part: each tested hour is priced at its checkpoints with and without the forecast drift.
pk <- bind_rows(keep); pred <- distinct(pk, time, model)
for (k in o$horizons) { x <- pk[pk$h == k, ]; pred[[paste0("d_", k)]] <- x$d[match(paste(pred$time, pred$model), paste(x$time, x$model))] }
tested <- function(close) floor((close - max(unlist(o$checkpoints))) / o$block) %in% unique(day[test])
st <- if (nrow(pred)) settle_e7s(load_index(dir, min(pred$time) - 2 * 3600, max(pred$time) + 400), pred, o) |> filter(tested(close)) else tibble()
names_shown <- c(lead = "lead", flow = "lead + flow", depth = "lead + depth", flow_depth = "lead + flow_depth", all = "all")
if (nrow(st)) {
  sc <- score_settle(st, o); num <- function(x) sprintf("%+.5f (%+.5f to %+.5f)", x$est, x$low, x$high)
  cat("\nSettlement log score with the forecast drift added, against no drift: mean gain per hour, 95% interval over hours.",
      "\nTo pass: above 0 at 1 minute and in the window (45, 30, 15, 5 s), and not clearly below 0 at 5 minutes.\n")
  tab <- bind_rows(lapply(names(names_shown), function(n) { x <- sc[sc$model == n, ]; if (!nrow(x)) return(NULL)
    tibble(inputs = names_shown[[n]], hours = max(x$hours), `5 minutes` = num(x[x$checkpoint == "5 minutes", ]),
           `1 minute` = num(x[x$checkpoint == "1 minute", ]), `in the window` = num(x[x$checkpoint == "in the window", ]),
           passes = if (settle_passes(x)) "yes" else "") }))
  print(as.data.frame(tab), row.names = FALSE)
} else { sc <- tibble(model = character()); cat("\nNo tested hour has a full settlement window recorded yet, so the settlement part is not scored.\n") }
if (verdict) {
  main <- r[!r$late, ]
  cat("\nVerdict for", if (final) "the held-out week:" else "the evaluation:", "R^2 at some horizon and the settlement score must both pass.\n")
  for (n in c("lead", flowish)) {
    r2_ok <- any(main$above_zero[main$inputs == n] & (n == "lead" | main$gain_above_zero[main$inputs == n]))
    st_ok <- settle_passes(sc[sc$model == n, ])
    cat(sprintf("  %-10s %s\n", n, if (r2_ok && st_ok) "passes" else paste0("does not pass (R^2 part ", if (r2_ok) "passes" else "fails", ", settlement part ", if (st_ok) "passes" else "fails", ")")))
  }
} else cat("\nNo verdict: these are", if (any(day >= start)) "partial results." else "development results, and the test has not started.", "\n")
saveRDS(list(r2 = r, settle = st), file.path("data", "e7s", paste0("results_", o$version, if (final) "_final" else "", ".rds")))
