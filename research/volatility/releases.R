#!/usr/bin/env Rscript
# w_release (Decision 29): does the release multiplier J fix the width across scheduled releases?
#   Rscript research/volatility/releases.R [folder] [--v1] [--final]
# Compares har_volume with and without J on the registered months (2025-03 to 2026-10, each fitted on earlier data),
# by the rule in research/registry/features.csv. Tests w_release_v2; --v1 repeats the rejected w_release.
# --final scores the confirmation stretch (November 2026). Use it once, after this test passes, log the run in
# research/registry/holdout.csv, and change nothing because of it.
source("research/history/history.R"); source("research/volatility/functions.R"); source("research/calendar/calendar.R")
holdout <- as.POSIXct("2026-11-01", tz = "UTC"); confirm_end <- as.POSIXct("2026-12-01", tz = "UTC"); from <- as.POSIXct("2025-03-01", tz = "UTC")   # as registered
args <- commandArgs(trailingOnly = TRUE); final <- "--final" %in% args; v1 <- "--v1" %in% args; args <- setdiff(args, c("--final", "--v1"))
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- vol_settings; rel <- load_releases()
m <- load_minutes(dir); m <- m[m$start < as.numeric(if (final) confirm_end else holdout), ]
d <- checkpoints(m, load_hours(m, load_settlements(dir)) |> filter(close <= max(m$start) + 60), o)
f0 <- forecast_all(m, d, o); f1 <- forecast_all(m, d, o, releases = rel, j_inputs = v1)
f <- f0 |> mutate(with_j = f1$har_volume)
f <- f[complete.cases(f[, c("har_volume", "with_j", "actual", "spot", "settle")]) & f$actual > 0, ]
f <- f[f$close > as.numeric(if (final) holdout else from), ]
utc <- function(t) as.POSIXct(t, origin = "1970-01-01", tz = "UTC")

# Checkpoints whose remaining time includes any release-window minute, and (for a look only) ones just after a window.
r <- match(rel$time, m$start); keep <- !is.na(r); r <- r[keep]; type <- rel$release[keep]
win <- sort(unique(as.vector(outer(r, 0:(o$release_minutes - 1), "+"))))
f$across <- findInterval(f$end, win) - findInterval(f$now, win) > 0
ends <- sort(r + o$release_minutes - 1); f$just_after <- !f$across & findInterval(f$now, ends) - findInterval(f$now - 30, ends) > 0
f$day <- format(utc(f$close - 1), "%Y-%m-%d"); f$week <- floor((f$close - 1) / (7 * 86400))
name <- if (v1) "w_release" else "w_release_v2"
saveRDS(f, file.path(dir, sprintf("release_forecasts_%s%s.rds", name, if (final) "_final" else "")))

cat(sprintf("%s: %d hours, %s to %s. Checkpoints across a release: %d, on %d release days.\n", if (final) "FINAL CHECK" else "Test period",
            n_distinct(f$close), format(utc(min(f$close)), "%Y-%m-%d"), format(utc(max(f$close)), "%Y-%m-%d"), sum(f$across), n_distinct(f$day[f$across])))
b <- vol_basics(m, d, o); rw <- release_windows(b, rel, o); j <- fit_jump(rw, max(m$start) + 60, o)
cat("\nJ fitted on every release up to the end of the data: extra variance in the 15 minutes, in ordinary minutes of BTC movement.\n")
print(data.frame(release = names(j), releases = as.integer(table(factor(rw$releases$release[rw$releases$time + 900 <= max(m$start)], names(j)))),
                 first_minute = round(sapply(j, `[`, 1), 1), first_5 = round(sapply(j, function(x) sum(x[1:5] - 1)), 1),
                 all_15 = round(sapply(j, function(x) sum(x - 1)), 1)), row.names = FALSE)

s0 <- log_score(f$settle, f$spot, f$har_volume, o$nu); s1 <- log_score(f$settle, f$spot, f$with_j, o$nu)
q0 <- qlike(f$actual, f$har_volume); q1 <- qlike(f$actual, f$with_j)
z0 <- log(f$settle / f$spot) / sqrt(f$har_volume); z1 <- log(f$settle / f$spot) / sqrt(f$with_j)
boot <- function(x, g, draws = 2000) { s <- tapply(x, g, sum); n <- tapply(x, g, length); set.seed(1)
  b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) }); c(mean(x), quantile(b, c(.025, .975))) }
iv <- function(v, digits = 4) sprintf(paste0("%+.", digits, "f (%+.", digits, "f to %+.", digits, "f)"), v[1], v[2], v[3])
row <- function(name, k, g) { a <- boot(s1[k] - s0[k], g[k]); b2 <- boot(q1[k] - q0[k], g[k])
  list(tab = tibble(checkpoints = name, n = sum(k), score_change = iv(a), qlike_change = iv(b2), z_sd = sprintf("%.2f -> %.2f", sd(z0[k]), sd(z1[k])),
                    beyond_2 = sprintf("%.1f%% -> %.1f%%", 100 * mean(abs(z0[k]) > 2), 100 * mean(abs(z1[k]) > 2))), score = a, qlike = b2) }
A <- row("across a release (by release day)", f$across, f$day); B <- row("all (by week)", rep(TRUE, nrow(f)), f$week)
C <- row(if (v1) "just after a release, look only (by day)" else "just after a release (by day)", f$just_after, f$day); D <- row("no release near (by week)", !f$across & !f$just_after, f$week)
cat("\nWith J against without, on the same checkpoints. score: settlement log score, higher is better. qlike: lower is better.",
    "\nz_sd should be near 1, and about 2.4% of settlements beyond 2 widths is right for this shape.\n")
print(as.data.frame(bind_rows(A$tab, B$tab, C$tab, D$tab)), row.names = FALSE)

cat("\nAcross a release, by type and minutes left (a look only):\n")
f$type <- NA_character_
for (i in seq_along(r)) { k <- f$across & is.na(f$type) & f$now < r[i] + o$release_minutes - 1 & f$end >= r[i]; f$type[k] <- type[i] }
print(as.data.frame(f |> mutate(ds = s1 - s0, z0 = z0, z1 = z1) |> filter(across) |> group_by(type, left) |>
  summarise(n = n(), score_change = round(mean(ds), 3), z_sd = sprintf("%.2f -> %.2f", sd(z0), sd(z1)), .groups = "drop")), row.names = FALSE)

# v2 adds a rule for the checkpoints just after a release, where v1 did harm.
passes <- A$score[2] > 0 && A$qlike[3] < 0 && B$score[3] >= 0 && (v1 || C$score[3] >= 0)
cat(sprintf("\nVerdict (%s): %s.", name, if (passes) "PASSES" else "does not pass"),
    sprintf("Across releases: score interval %s 0, qlike interval %s 0. All checkpoints: score interval %s.%s\n",
            if (A$score[2] > 0) "above" else "not above", if (A$qlike[3] < 0) "below" else "not below",
            if (B$score[3] >= 0) "not entirely below 0" else "entirely below 0",
            if (v1) "" else sprintf(" Just after a release: score interval %s.", if (C$score[3] >= 0) "not entirely below 0" else "entirely below 0")))
if (!final) cat("Confirm once on the held-out period with --final.\n")
