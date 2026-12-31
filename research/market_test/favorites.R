#!/usr/bin/env Rscript
# Does the crowd's favorite win, and does buying it pay? (exploration, December 30, 2026; not a registered test)
#   Rscript research/market_test/favorites.R
# For every strike and checkpoint in the model-versus-market sample (market_test_corrected.rds: 1,492 hourly KXBTCD events,
# February 1 to October 31, 2026, quotes 30, 15 and 5 minutes before settlement), the favorite is the side whose
# mid-price is above 50 cents: YES when the market says "above the strike" is more likely, NO otherwise. Win rate is how
# often that side won. Buying it as a taker pays the ask (YES) or 1 - bid (NO) plus Kalshi's taker fee, 7% x p x (1 - p)
# per contract (plan Section 3.3), and returns $1 if it wins. Intervals: 95%, clustered by event (all strikes of an
# event settle on the same number). Uses no held-out data.
suppressPackageStartupMessages(library(dplyr))
options(width = 200)
x <- readRDS("data/history/market_test_corrected.rds") |>
  filter(!is.na(bid), !is.na(ask), ask > bid, bid > 0, ask < 1) |>
  mutate(mid = (bid + ask) / 2) |>
  filter(mid != 0.5) |>
  mutate(yes_fav = mid > 0.5,
         fav_mid = ifelse(yes_fav, mid, 1 - mid),
         fav_won = ifelse(yes_fav, won, 1 - won),
         fav_ask = ifelse(yes_fav, ask, 1 - bid),
         fee = 0.07 * fav_ask * (1 - fav_ask),
         profit = fav_won - fav_ask - fee,
         price_bucket = cut(fav_mid, c(.5, .6, .7, .8, .9, .95, 1), right = FALSE, include.lowest = TRUE,
                            labels = c("50-60c", "60-70c", "70-80c", "80-90c", "90-95c", "95-99c")))

# Mean of `v` with a 95% interval from event-level means (each event weighted by its rows).
clustered <- function(v, event) {
  s <- tapply(v, event, sum); n <- tapply(v, event, length)
  m <- sum(s) / sum(n)
  r <- (s - m * n) / mean(n)                      # cluster residuals, scaled to the mean cluster size
  se <- sqrt(sum(r^2) / (length(s) * (length(s) - 1)))
  c(mean = m, low = m - 1.96 * se, high = m + 1.96 * se)
}
summarise_fav <- function(d) {
  p <- clustered(d$profit, d$event)
  tibble(strikes = nrow(d), events = n_distinct(d$event), `favorite won` = sprintf("%.1f%%", 100 * mean(d$fav_won)),
         `its price (mid)` = sprintf("%.1fc", 100 * mean(d$fav_mid)), `price paid (ask + fee)` = sprintf("%.1fc", 100 * mean(d$fav_ask + d$fee)),
         `profit per contract` = sprintf("%+.2fc (%+.2f to %+.2f)", 100 * p[["mean"]], 100 * p[["low"]], 100 * p[["high"]]))
}

cat(sprintf("%s strike checkpoints in %d events, February 1 to October 31, 2026\n\n", format(nrow(x), big.mark = ","), n_distinct(x$event)))
cat("ALL FAVORITES (the side priced above 50c), bought at the ask with the taker fee\n")
print(as.data.frame(summarise_fav(x)), row.names = FALSE)
cat("\nBY HOW STRONG THE FAVORITE IS\n")
print(as.data.frame(x |> group_by(price_bucket) |> group_modify(~ summarise_fav(.x)) |> ungroup()), row.names = FALSE)
cat("\nBY TIME LEFT\n")
print(as.data.frame(x |> group_by(`minutes left` = left) |> group_modify(~ summarise_fav(.x)) |> ungroup()), row.names = FALSE)
cat("\nYES FAVORITES ONLY (\"above the strike\" priced over 50c) AGAINST NO FAVORITES\n")
print(as.data.frame(x |> group_by(favorite = ifelse(yes_fav, "YES (above)", "NO (below)")) |> group_modify(~ summarise_fav(.x)) |> ungroup()),
      row.names = FALSE)

# What a favorite strategy has to overcome: break-even win rate at the price actually paid, against the win rate.
cat("\nBREAK-EVEN: to profit, the favorite must win more often than the price paid (ask + fee)\n")
print(as.data.frame(x |> group_by(price_bucket) |>
  summarise(`win rate` = sprintf("%.1f%%", 100 * mean(fav_won)), `needed to break even` = sprintf("%.1f%%", 100 * mean(fav_ask + fee)),
            `losses one win covers` = sprintf("%.2f", mean((1 - fav_ask - fee) / (fav_ask + fee))), .groups = "drop")), row.names = FALSE)
