#!/usr/bin/env Rscript
# w_season_v2 (Decision 29): does fitting the seasonal factor without release windows improve ordinary days?
#   Rscript research/volatility/season.R [folder] [--final]
# Compares har_volume with the current seasonal factor and with one fitted without release windows (no J), on the
# registered months (2025-03 to 2026-10, each fitted on earlier data), by the rule in research/registry/features.csv.
# --final scores the confirmation stretch (November 2026). Use it once, after this test passes, log the run in
# research/registry/holdout.csv, and change nothing because of it.
source("research/history/history.R"); source("research/volatility/functions.R"); source("research/calendar/calendar.R")
holdout <- as.POSIXct("2026-11-01", tz = "UTC"); confirm_end <- as.POSIXct("2026-12-01", tz = "UTC"); from <- as.POSIXct("2025-03-01", tz = "UTC")   # as registered
args <- commandArgs(trailingOnly = TRUE); final <- "--final" %in% args; args <- setdiff(args, "--final")
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- vol_settings; rel <- load_releases()
m <- load_minutes(dir); m <- m[m$start < as.numeric(if (final) confirm_end else holdout), ]
d <- checkpoints(m, load_hours(m, load_settlements(dir)) |> filter(close <= max(m$start) + 60), o)
f0 <- forecast_all(m, d, o); f1 <- forecast_all(m, d, o, releases = rel, jump = FALSE)
f <- f0 |> mutate(without = f1$har_volume)
f <- f[complete.cases(f[, c("har_volume", "without", "actual", "spot", "settle")]) & f$actual > 0, ]
f <- f[f$close > as.numeric(if (final) holdout else from), ]
utc <- function(t) as.POSIXct(t, origin = "1970-01-01", tz = "UTC")

# Checkpoints whose remaining time includes a release-window minute, and the target: ordinary weekdays at release clock times.
r <- match(rel$time, m$start); r <- r[!is.na(r)]
win <- sort(unique(as.vector(outer(r, 0:(o$release_minutes - 1), "+"))))
f$across <- findInterval(f$end, win) - findInterval(f$now, win) > 0
zone <- release_clock(m$start, rel, o); cz <- cumsum(zone); f$target <- cz[f$end] - cz[f$now] > 0
ny_hour <- as.POSIXlt(utc(f$close), tz = "America/New_York")$hour
f$window <- ifelse(ny_hour <= 11, "morning (8:30)", "afternoon (2:00 and 2:30)")
f$day <- format(utc(f$close - 1), "%Y-%m-%d"); f$week <- floor((f$close - 1) / (7 * 86400))
saveRDS(f, file.path(dir, sprintf("season_forecasts_w_season_v2%s.rds", if (final) "_final" else "")))
stopifnot(!any(f$target & f$across))

cat(sprintf("%s: %d hours, %s to %s. Target checkpoints: %d, on %d ordinary weekdays.\n", if (final) "FINAL CHECK" else "Test period",
            n_distinct(f$close), format(utc(min(f$close)), "%Y-%m-%d"), format(utc(max(f$close)), "%Y-%m-%d"), sum(f$target), n_distinct(f$day[f$target])))

s0 <- log_score(f$settle, f$spot, f$har_volume, o$nu); s1 <- log_score(f$settle, f$spot, f$without, o$nu)
q0 <- qlike(f$actual, f$har_volume); q1 <- qlike(f$actual, f$without)
z0 <- log(f$settle / f$spot) / sqrt(f$har_volume); z1 <- log(f$settle / f$spot) / sqrt(f$without)
boot <- function(x, g, draws = 2000) { s <- tapply(x, g, sum); n <- tapply(x, g, length); set.seed(1)
  b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) }); c(mean(x), quantile(b, c(.025, .975))) }
iv <- function(v, digits = 4) sprintf(paste0("%+.", digits, "f (%+.", digits, "f to %+.", digits, "f)"), v[1], v[2], v[3])
row <- function(name, k, g) { a <- boot(s1[k] - s0[k], g[k]); b2 <- boot(q1[k] - q0[k], g[k])
  list(tab = tibble(checkpoints = name, n = sum(k), score_change = iv(a), qlike_change = iv(b2), width = sprintf("%.3f", mean(sqrt(f$without[k] / f$har_volume[k]))),
                    z_sd = sprintf("%.3f -> %.3f", sd(z0[k]), sd(z1[k]))), score = a, qlike = b2) }
A <- row("target: ordinary weekdays at release times (by day)", f$target, f$day)
B <- row("all without a release (by week)", !f$across, f$week)
C <- row("across a release, report only (by day)", f$across, f$day)
D <- row("everything else (by week)", !f$across & !f$target, f$week)
cat("\nWithout release windows in the seasonal factor, against the current one, on the same checkpoints.",
    "\nscore: settlement log score, higher is better. qlike: lower is better. width: new width / old, on average. z_sd should be near 1.\n")
print(as.data.frame(bind_rows(A$tab, B$tab, C$tab, D$tab)), row.names = FALSE)

cat("\nTarget checkpoints by window and minutes left (a look only):\n")
print(as.data.frame(f |> mutate(ds = s1 - s0, z0 = z0, z1 = z1, w = sqrt(without / har_volume)) |> filter(target) |> group_by(window, left) |>
  summarise(n = n(), score_change = round(mean(ds), 4), width = round(mean(w), 3), z_sd = sprintf("%.3f -> %.3f", sd(z0), sd(z1)), .groups = "drop")), row.names = FALSE)

passes <- if (final) A$score[3] >= 0 else A$score[2] > 0 && B$score[3] >= 0
cat(sprintf("\nVerdict (w_season_v2%s): %s.", if (final) ", held-out check" else "", if (passes) "PASSES" else "does not pass"),
    if (final) sprintf("Target: score interval %s.\n", if (A$score[3] >= 0) "not entirely below 0" else "entirely below 0") else
      sprintf("Target: score interval %s 0. All without a release: score interval %s.\n", if (A$score[2] > 0) "above" else "not above",
              if (B$score[3] >= 0) "not entirely below 0" else "entirely below 0"))
if (!final && passes) cat("Confirm once on the held-out period with --final.\n")
