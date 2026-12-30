#!/usr/bin/env Rscript
# How often E9-M's loss stops (Decision 80: $3 of realized loss in one New York day, or $10 in total) would end its live
# test by chance, from a day-block bootstrap over events settling February to October 2026 (plan Decision 91).
#   Rscript research/robustness/e9m_stops.R
# Exploration: it uses the longshot table (data/history/longshot_trades.rds, prices 30 minutes before each hourly
# settlement), touches no held-out data, and changes no registered rule. Each simulated test runs 8 weeks or until 300
# events with a fill, like E9-M's live test.
source("research/robustness/functions.R"); o <- stop_settings
options(width = 200)
x <- readRDS("data/history/longshot_trades.rds")
rel <- release_times()
picks <- c("nearest", "random", "farthest")
cands <- setNames(lapply(picks, function(p) e9m_candidates(x, rel, o, p)), picks)
c0 <- cands$random
# Adverse selection: in the flow study, resting orders filled in E9-M's slice made +0.63 cents per contract against
# +1.9 for sales at random moments, so fills cost about 1.3 cents per contract.
shifts <- c("none" = 0, "1.3 cents" = .013)
rates <- c(.25, .5, .75)   # with every event filled there would be no room for adverse selection

cat(sprintf("Candidates: %s events on %d New York days (%.1f a day), hours with a release left out. One sale per event at the best YES ask, 3 to 20 cents.\n",
            format(nrow(c0), big.mark = ","), n_distinct(c0$nyday), nrow(c0) / n_distinct(c0$nyday)))
for (p in picks) cat(sprintf("  %-8s strike: average ask %.1f cents, YES won %.1f%%, profit per sale at a random moment %+.2f cents\n",
                             p, 100 * mean(cands[[p]]$ask), 100 * mean(cands[[p]]$won), 100 * mean(cands[[p]]$profit)))

summarise_tests <- function(s) tibble(`fills a day` = mean(s$fills / pmax(s$days, 1)), `profit per fill` = sprintf("%+.2f", 100 * sum(s$profit) / sum(s$fills)),
                                      `test days` = mean(s$days), `$3 day stop` = mean(s$day_stop), `$10 total stop` = mean(s$total_stop),
                                      `either stop` = mean(s$day_stop | s$total_stop))
pct <- function(d) mutate(d, across(c(`$3 day stop`, `$10 total stop`, `either stop`), ~ sprintf("%.1f%%", 100 * .x)),
                          across(c(`fills a day`, `test days`), ~ round(.x, 1)))

cat("\nCHANCE THAT A STOP ENDS THE TEST, IF E9-M WORKS AS THE HISTORY SAYS (random qualifying strike; whole days resampled)\n")
main <- bind_rows(lapply(names(shifts), function(sh) bind_rows(lapply(rates, function(r) {
  a <- tilt_for(c0, shifts[[sh]])
  d <- simulate_tests(c0, r, a, "days", o); e <- simulate_tests(c0, r, a, "events", o)
  summarise_tests(d) |> mutate(`fill rate` = r, `adverse selection` = sh, `either, events shuffled` = sprintf("%.1f%%", 100 * mean(e$day_stop | e$total_stop)),
                               .before = 1)
}))))
print(as.data.frame(pct(main)), row.names = FALSE)

cat("\nBY WHICH STRIKE E9-M JOINS (fill rate 0.5, adverse selection 1.3 cents)\n")
by_pick <- bind_rows(lapply(picks, function(p) summarise_tests(simulate_tests(cands[[p]], .5, tilt_for(cands[[p]], .013), "days", o)) |>
                              mutate(strike = p, .before = 1)))
print(as.data.frame(pct(by_pick)), row.names = FALSE)

cat("\nSTOPS SET BY THE BOOTSTRAP (Decision 91's rule; random strike, adverse selection 1.3 cents)\n")
for (r in rates) {
  a <- tilt_for(c0, .013)
  set.seed(2); lows <- unlist(lapply(1:40, function(k) { f <- fills(c0$won, r, a); d <- c0[f, ]; tapply(d$profit, d$nyday, function(p) min(cumsum(p), 0)) }))
  s <- simulate_tests(c0, r, a, "days", modifyList(o, list(day_stop = Inf, total_stop = Inf)))
  cat(sprintf("  fill rate %.2f: a day's realized loss reaches $%.2f on 1%% of days, and $%.2f on some day in 5%% of tests; the running total reaches -$%.2f in 5%% of tests; median test profit %+.2f dollars\n",
              r, -quantile(lows, .01), -quantile(s$low_day, .05), -quantile(s$low_total, .05), median(s$profit)))
}
