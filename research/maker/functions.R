# The maker rules' shadow phase (plan Section 13, "E9-M" and "E10-M"): summaries of engine/build/kalshi_shadow's CSV
# files, E9-M's (data/shadow_maker) or E10-M's (data/shadow_favorite). Not pass or fail. The pass rules are fixed in the
# registry (b_longshot_maker, b_favorite_maker) and judged only on the live runs.
#
# Each hypothetical order rested one contract at YES price P (cents): E9-M's always a YES ask (it sells YES, buying NO),
# E10-M's a YES ask or a YES bid, in its files' `side` column ("no" or "yes", the side bought). For a fill, with p1 at t
# seconds after it FV_t and Kalshi's result Y (1 or 0), Section 11's markout is M_t = d (100 FV_t - P), d = +1 for a
# YES bid and -1 for a YES ask: KXBTCD charges no maker fee. M_0 is the spread captured; settlement profit is
# d (100 Y - P). One contract per event, so per event is per fill.
suppressMessages(library(dplyr))

# The three files, with any rows written twice (a rerun after a crash) kept once.
shadow_read <- function(dir) {
  rd <- function(f) { p <- file.path(dir, f); if (!file.exists(p)) stop("missing ", p); read.csv(p, stringsAsFactors = FALSE) }
  orders <- distinct(rd("orders.csv"), model, event, order, .keep_all = TRUE)
  if (!"side" %in% names(orders)) orders$side <- rep("no", nrow(orders))   # E9-M's files: every order a YES ask
  list(orders = orders, trades = distinct(rd("trades.csv")), events = distinct(rd("events.csv"), model, settles, .keep_all = TRUE))
}

# Session tiers of Section 11: US hours are 9:30 to 16:00 New York time on weekdays.
session_tier <- function(ms) {
  t <- as.POSIXct(ms / 1000, origin = "1970-01-01", tz = "America/New_York")
  wday <- as.integer(format(t, "%u")); mins <- as.integer(format(t, "%H")) * 60 + as.integer(format(t, "%M"))
  ifelse(wday >= 6, "weekend", ifelse(mins >= 570 & mins < 960, "US hours", "other weekday"))
}

# One row per fill, with the markouts in cents.
fills <- function(orders) {
  if (!"side" %in% names(orders)) orders$side <- rep("no", nrow(orders))
  orders |> filter(!is.na(fill)) |>
    mutate(d = ifelse(side == "yes", 1, -1),
           m0 = d * (100 * p1_fill - price), m10 = d * (100 * p1_10 - price), m60 = d * (100 * p1_60 - price),
           m300 = d * (100 * p1_300 - price), settle = ifelse(is.na(result), NA, d * (100 * result - price)),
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

# E10-M's files only (seconds_in_range): of the seconds some strike's price was in the rule's range while quoting was
# allowed and nothing had filled, the share in which no strike cleared the p1 margin, and the hours it did so throughout.
margin_table <- function(events) {
  events |> group_by(model) |>
    summarise(margin_blocked = sprintf("%.0f%%", 100 * sum(pmax(seconds_in_range - seconds_candidate, 0)) / pmax(sum(seconds_in_range), 1)),
              hours_in_range = sum(seconds_in_range > 0), hours_never_cleared = sum(seconds_in_range > 0 & seconds_candidate == 0),
              in_range_s = sum(seconds_in_range), .groups = "drop") |>
    arrange(desc(model))
}

markout_table <- function(f) {
  f |> group_by(model) |>
    summarise(fills = n(), price = sprintf("%.1f", mean(price)), p1 = sprintf("%.1f", 100 * mean(p1_fill, na.rm = TRUE)),
              `spread (M0)` = mean_se(m0), M10 = mean_se(m10), M60 = mean_se(m60), M300 = mean_se(m300),
              settlement = mean_se(settle), .groups = "drop") |>
    arrange(desc(model))
}

# Markouts by the side bought (E10-M): YES bids and YES asks.
side_table <- function(f) {
  f |> mutate(side = ifelse(side == "yes", "YES bid", "YES ask")) |> group_by(model, side) |>
    summarise(fills = n(), price = sprintf("%.1f", mean(price)), M300 = mean_se(m300), settlement = mean_se(settle), .groups = "drop") |>
    arrange(desc(model), side)
}

order_table <- function(orders) {
  orders |> mutate(why = ifelse(!is.na(fill), "filled", ifelse(cancel_reason == "" | is.na(cancel_reason), "open at end", cancel_reason))) |>
    group_by(model, why) |> summarise(orders = n(), median_life_s = round(median(((ifelse(is.na(fill), dead, fill)) - live) / 1000, na.rm = TRUE)),
                                      median_ahead = round(median(ahead)), .groups = "drop") |>
    arrange(desc(model), desc(orders))
}
