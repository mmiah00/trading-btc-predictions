#!/usr/bin/env Rscript
# Groundwork for E10-M (b_favorite_maker, registered 2027-01-01 from it): resting bids on the favorite, the other side of b_cheap_side_maker's
# slice, which passed on February to October and on November 2026.
#   Rscript research/robustness/e10m_stops.R
# Exploration on events settling February to October 2026 only (the flow study's sample and stage 1's events); November,
# used once by b_cheap_side_maker's confirmation, is not read. Changes no registered rule.
#   1. The morning: the slice by New York settlement hour, and with neighbouring windows left out instead of 8 a.m. to
#      noon (plan Decision 90: a choice found by looking needs its neighbours at t > 1).
#   2. One contract per event: does the first trade on a strike earn what all resting orders earn? E10-M keeps only
#      its first fill, so a strike's first trade is closer to what it gets than the average over every trade.
#   3. Loss stops: how often a $3 daily pause and a $10 total stop would fire on a working E10-M, from a bootstrap of
#      whole New York days (Decision 91), at fill rates of 25 to 75% and with or without extra adverse selection for
#      waiting at the back of the queue.
source("research/flow/functions.R"); source("research/robustness/functions.R")
options(width = 200); o <- e10m_settings
cache <- file.path("data", "history", "cheap_side_slice.rds")
if (!file.exists(cache)) {
  files <- c(list.files(file.path("data", "history", "kalshi_trades"), "\\.parquet$", full.names = TRUE),
             list.files(file.path("data", "history", "kalshi_trades_stage1"), "\\.parquet$", full.names = TRUE))
  s <- cheap_side_slice(files)
  s <- s[s$close > day_ts("2026-02-01") & s$close <= day_ts("2026-11-01"), ]
  saveRDS(s, cache)
}
s <- readRDS(cache); rel <- release_times()
s$hour <- ny_close(s$close)$hour; s$day <- s$close %/% 86400
cat(sprintf("Slice, February to October 2026: %s events on %d days, %s trades, %s contracts\n",
            format(n_distinct(s$event), big.mark = ","), n_distinct(s$day), format(nrow(s), big.mark = ","), format(round(sum(s$contracts)), big.mark = ",")))

# Contract-weighted profit with whole UTC days resampled, as b_cheap_side_maker's rule.
verdict <- function(x) {
  d <- x |> group_by(day) |> summarise(events = n_distinct(event), trades = n(), profit = sum(maker_profit * contracts), contracts = sum(contracts), .groups = "drop")
  v <- cheap_side_verdict(d); se <- (v$high - v$low) / (2 * 1.96)
  tibble(cents = sprintf("%+.2f (%+.2f to %+.2f)", 100 * v$estimate, 100 * v$low, 100 * v$high), t = round(v$estimate / se, 1), events = v$events)
}
cat("\n1. BY NEW YORK SETTLEMENT HOUR (resting order's profit per contract)\n")
by_hour <- bind_rows(lapply(0:23, function(h) verdict(s[s$hour == h, ]) |> mutate(hour = sprintf("%02d:00", h), .before = 1)))
print(as.data.frame(by_hour), row.names = FALSE)
cat("\nLeaving out a window of settlement hours: what is left, and what is left out\n")
windows <- list("none" = integer(), "8-12 (draft)" = 8:11, "7-11" = 7:10, "9-13" = 9:12, "8-11" = 8:10, "9-12" = 9:11, "7-12" = 7:11, "8-13" = 8:12)
by_window <- bind_rows(lapply(names(windows), function(w) {
  h <- windows[[w]]; keep <- verdict(s[!s$hour %in% h, ])
  out <- if (length(h)) verdict(s[s$hour %in% h, ]) else tibble(cents = "", t = NA, events = NA)
  tibble(`left out` = w, kept = keep$cents, `kept t` = keep$t, `left-out part` = out$cents, `left-out t` = out$t)
}))
print(as.data.frame(by_window), row.names = FALSE)

cat("\n2. ONE CONTRACT PER STRIKE (release hours and 8 a.m. to noon left out; whole New York days resampled)\n")
q <- s[!in_release_hour(s$close, rel) & !s$hour %in% o$skip_hours, ]; q$nyday <- ny_close(q$close)$day
ci <- function(x, day) { d <- split(x, day); set.seed(1); b <- replicate(2000, mean(unlist(d[sample.int(length(d), replace = TRUE)])))
  sprintf("%+.2f (%+.2f to %+.2f) cents", 100 * mean(x), 100 * quantile(b, .025), 100 * quantile(b, .975)) }
per <- q |> group_by(event, nyday, ticker, taker_yes) |>
  summarise(trades = n(), won = taker_won[1], first = maker_profit[which.min(time)], avg = mean(maker_profit), .groups = "drop")
cat(sprintf("  %s strikes' cheap sides traded in the slice, in %s events\n", format(nrow(per), big.mark = ","), format(n_distinct(per$event), big.mark = ",")))
cat("  each strike's first trade      ", ci(per$first, per$nyday), "\n")
cat("  each strike's average trade    ", ci(per$avg, per$nyday), "\n")
cat("  every trade, counted once      ", ci(q$maker_profit, q$nyday), "\n")
cat(sprintf("  trades per strike in the band: median %.0f where the cheap side lost, %.0f where it won\n", median(per$trades[per$won == 0]), median(per$trades[per$won == 1])))

cat("\n3. LOSS STOPS: one contract per event, held to settlement\n")
picks <- c("strike", "earliest")
cands <- setNames(lapply(picks, function(p) e10m_candidates(s, rel, o, p)), picks)
c0 <- cands$strike
cat(sprintf("Candidates: %s events on %d New York days (%.1f a day)\n", format(nrow(c0), big.mark = ","), n_distinct(c0$nyday), nrow(c0) / n_distinct(c0$nyday)))
for (p in picks) cat(sprintf("  %-8s: favorite bought at %.1f cents on average, favorite lost %.1f%%, profit per contract %s, SD %.1f\n",
                             p, 100 * (1 - mean(cands[[p]]$price)), 100 * mean(cands[[p]]$won), ci(cands[[p]]$profit, cands[[p]]$nyday), 100 * sd(cands[[p]]$profit)))
summarise_tests <- function(x) tibble(`fills a day` = round(mean(x$fills / pmax(x$days, 1)), 1), `profit per fill` = sprintf("%+.2f", 100 * sum(x$profit) / sum(x$fills)),
                                      `test days` = round(mean(x$days), 1), `tests with a pause` = sprintf("%.1f%%", 100 * mean(x$paused > 0)),
                                      `days paused` = round(mean(x$paused), 1), `fail ($10 stop)` = sprintf("%.1f%%", 100 * mean(x$fail)))
shifts <- c("none" = 0, "1 cent" = .01, "2 cents" = .02)
rates <- c(.25, .5, .75)
cat("\nChance that the $10 stop fails a working E10-M ($3 daily pause, test ends at 300 fills or 8 weeks; first fill on a random strike; whole days resampled)\n")
main <- bind_rows(lapply(names(shifts), function(sh) bind_rows(lapply(rates, function(r)
  summarise_tests(simulate_tests(c0, r, tilt_for(c0, shifts[[sh]]), "days", o)) |> mutate(`fill rate` = r, `extra adverse selection` = sh, .before = 1)))))
print(as.data.frame(main), row.names = FALSE)
cat("\nBy which trade is taken (fill rate 0.5, extra adverse selection 1 cent)\n")
print(as.data.frame(bind_rows(lapply(picks, function(p) summarise_tests(simulate_tests(cands[[p]], .5, tilt_for(cands[[p]], .01), "days", o)) |>
  mutate(trade = p, .before = 1)))), row.names = FALSE)
cat("\nStops the bootstrap would set (Decision 91: fire in at most about 5% of working tests; first fill on a random strike, extra adverse selection 1 cent)\n")
for (r in rates) {
  a <- tilt_for(c0, .01)
  set.seed(2); lows <- unlist(lapply(1:40, function(k) { f <- fills(c0$won, r, a); d <- c0[f, ]; tapply(d$profit, d$nyday, function(p) min(cumsum(p), 0)) }))
  x <- simulate_tests(c0, r, a, "days", modifyList(o, list(day_stop = Inf, total_stop = Inf)))
  y <- simulate_tests(c0, r, a, "days", modifyList(o, list(total_stop = Inf)))
  cat(sprintf("  fill rate %.2f: a day's loss reaches $%.2f on 1%% of days; the running total reaches -$%.2f in 5%% of tests without a daily pause, -$%.2f with the $3 pause; median test profit %+.2f dollars\n",
              r, -quantile(lows, .01), -quantile(x$low_total, .05), -quantile(y$low_total, .05), median(y$profit)))
}
