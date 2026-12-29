# E9-M's shadow phase (plan Section 13, "E9-M"): summaries of engine/build/kalshi_shadow's CSV files. Not pass or
# fail. The pass rule is fixed in the registry (b_longshot_maker) and judged only on the live run.
#
# Each hypothetical order sold one YES contract at its price P (cents). For a fill, with p1 at t seconds after it FV_t
# and Kalshi's result Y (1 or 0), Section 11's markout for a short YES is M_t = P - 100 FV_t: KXBTCD charges no maker
# fee. M_0 is the spread captured; settlement profit is P - 100 Y. One contract per event, so per event is per fill.
suppressMessages(library(dplyr))

# The three files, with any rows written twice (a rerun after a crash) kept once.
shadow_read <- function(dir) {
  rd <- function(f) { p <- file.path(dir, f); if (!file.exists(p)) stop("missing ", p); read.csv(p, stringsAsFactors = FALSE) }
  list(orders = distinct(rd("orders.csv"), model, event, order, .keep_all = TRUE),
       trades = distinct(rd("trades.csv")),
       events = distinct(rd("events.csv"), model, settles, .keep_all = TRUE))
}

# Session tiers of Section 11: US hours are 9:30 to 16:00 New York time on weekdays.
session_tier <- function(ms) {
  t <- as.POSIXct(ms / 1000, origin = "1970-01-01", tz = "America/New_York")
  wday <- as.integer(format(t, "%u")); mins <- as.integer(format(t, "%H")) * 60 + as.integer(format(t, "%M"))
  ifelse(wday >= 6, "weekend", ifelse(mins >= 570 & mins < 960, "US hours", "other weekday"))
}

# One row per fill, with the markouts in cents.
fills <- function(orders) {
  orders |> filter(!is.na(fill)) |>
    mutate(m0 = price - 100 * p1_fill, m10 = price - 100 * p1_10, m60 = price - 100 * p1_60, m300 = price - 100 * p1_300,
           settle = ifelse(is.na(result), NA, price - 100 * result),
           residual = ifelse(is.na(result), NA, 100 * (p1_300 - result)),
           minutes_left = (settles - fill) / 60000,
           left = cut(minutes_left, c(0, 30, 50, 61), labels = c("10-30 min", "30-50 min", "50-60 min"), right = FALSE),
           tier = session_tier(fill), in_flight = !is.na(cancel) & fill >= cancel)
}

# Mean and standard error, in a "mean (se)" string; fills in different events are independent draws.
mean_se <- function(x) {
  x <- x[!is.na(x)]
  if (!length(x)) return("none")
  if (length(x) == 1) return(sprintf("%+.2f (n = 1)", x))
  sprintf("%+.2f (%.2f)", mean(x), sd(x) / sqrt(length(x)))
}

# Per fill model: how many hours ran, allowed quoting, had a qualifying strike, quoted, and filled.
hours_table <- function(events) {
  events |> group_by(model) |>
    summarise(hours = n(), allowed = sum(seconds_open > 0), qualified = sum(seconds_candidate > 0), quoted = sum(quotes > 0),
              filled = sum(!is.na(fill)), fill_rate = sprintf("%.0f%%", 100 * filled / pmax(allowed, 1)), .groups = "drop") |>
    arrange(desc(model))
}

markout_table <- function(f) {
  f |> group_by(model) |>
    summarise(fills = n(), price = sprintf("%.1f", mean(price)), p1 = sprintf("%.1f", 100 * mean(p1_fill, na.rm = TRUE)),
              `spread (M0)` = mean_se(m0), M10 = mean_se(m10), M60 = mean_se(m60), M300 = mean_se(m300),
              settlement = mean_se(settle), .groups = "drop") |>
    arrange(desc(model))
}

order_table <- function(orders) {
  orders |> mutate(why = ifelse(!is.na(fill), "filled", ifelse(cancel_reason == "" | is.na(cancel_reason), "open at end", cancel_reason))) |>
    group_by(model, why) |> summarise(orders = n(), median_life_s = round(median(((ifelse(is.na(fill), dead, fill)) - live) / 1000, na.rm = TRUE)),
                                      median_ahead = round(median(ahead)), .groups = "drop") |>
    arrange(desc(model), desc(orders))
}
