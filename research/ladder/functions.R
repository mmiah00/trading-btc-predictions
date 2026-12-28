# E4, ladder shape: a strike priced out of line with its neighbours (plan Section 13, E4; registry row e4_kink).
# Needs no model: the fair price comes from Kalshi's own ladder.
suppressMessages({ library(dplyr); library(pricingcore) })
source("research/fees.R")

ladder_settings <- list(
  from = "2026-02-01", to = "2026-11-01",   # the market test's sampled events (research/market_test); November stays unseen
  confirm_to = "2026-12-01",
  minutes = 5:55,                           # minutes before settlement that are scanned; markets open 60 minutes before
  nu = 5,                                   # Kalshi's fitted curve, as in the market test
  near = 0.5,                               # strikes closer than this many Kalshi widths are skipped (Decision 4)
  low = 0.04, high = 0.96,                  # mids outside this range are skipped: the 1-cent tick makes them noisy
  spacing = 100,                            # the neighbours must be the strikes $100 below and above
  agree = 0.01,                             # ... and agree with each other within a cent, so a strike next to an
                                            #     outlier is not mistaken for one
  buffer = 0.01,                            # edge needed after the fee, as in paper trading
  split = "2026-07-01",                     # the rule must also hold in each half
  min_trades = 100, draws = 2000
)

# Kalshi's fitted curve at every minute, and each strike's gap from a fair price that the curve and its two neighbours
# give. The curve takes out the ladder's usual shape; the neighbours' average gap takes out any smooth tilt (such as a
# longshot bias), so only a strike that is out of line with the strikes next to it shows an edge.
#   candles: event, close, strike, won, end, bid, ask (YES prices in dollars; NA where a side is empty)
ladder_kinks <- function(candles, o = ladder_settings) {
  d <- candles |> mutate(left = (close - end) %/% 60) |> filter(left %in% c(o$minutes, max(o$minutes) + 1)) |>
    mutate(id = close * 100 + left) |> arrange(id, strike)   # fit_ladders needs each moment's rows together
  f <- fit_ladders(d$id, d$strike, d$bid, d$ask, nu = o$nu)
  d |> inner_join(f |> filter(ok, !crossed) |> select(id, center = mean, width = sd), by = "id") |>
    mutate(z = (center - strike) / width, p_fit = shape_cdf(z, o$nu), mid = (bid + ask) / 2, gap = mid - p_fit) |>
    arrange(id, strike) |> group_by(id) |>
    mutate(gap_below = ifelse(lag(strike) == strike - o$spacing, lag(gap), NA_real_),
           gap_above = ifelse(lead(strike) == strike + o$spacing, lead(gap), NA_real_)) |>
    ungroup() |>
    mutate(fair = p_fit + (gap_below + gap_above) / 2,
           edge_yes = fair - ask - fee(ask),               # buy YES at the ask
           edge_no = bid - fair - fee(1 - bid))            # buy NO at 1 minus the YES bid
}

# Strikes worth buying at a minute: the edge beats the buffer, on the same side, at that minute and the one before,
# and the two neighbours agree with each other.
ladder_signals <- function(k, o = ladder_settings) {
  side <- ifelse(k$edge_yes > o$buffer, "YES", ifelse(k$edge_no > o$buffer, "NO", NA))
  usable <- abs(k$z) >= o$near & k$mid >= o$low & k$mid <= o$high & abs(k$gap_below - k$gap_above) <= o$agree + 1e-9
  k$side <- ifelse(usable, side, NA)
  before <- k |> transmute(event, strike, left = left - 1, side_before = side)
  k |> left_join(before, by = c("event", "strike", "left")) |>
    filter(left %in% o$minutes, !is.na(side), !is.na(side_before), side == side_before)
}

# One contract on the first signal in each event (the earliest minute; the largest edge if several), held to settlement.
# profit_next prices the same trade at the quote a minute later.
ladder_trades <- function(k, o = ladder_settings) {
  later <- k |> transmute(event, strike, left = left + 1, bid_next = bid, ask_next = ask)
  ladder_signals(k, o) |> mutate(edge = pmax(edge_yes, edge_no)) |>
    group_by(event) |> arrange(desc(left), desc(edge), .by_group = TRUE) |> slice_head(n = 1) |> ungroup() |>
    left_join(later, by = c("event", "strike", "left")) |>
    mutate(price = ifelse(side == "YES", ask, 1 - bid), cost = price + fee(price),
           payoff = ifelse(side == "YES", won, 1 - won), profit = payoff - cost,
           price_next = ifelse(side == "YES", ask_next, 1 - bid_next), profit_next = payoff - (price_next + fee(price_next)))
}

# Average and 95% interval, resampling whole UTC days: hours in one day share BTC's path.
by_day <- function(x, close, draws = ladder_settings$draws) {
  ok <- is.finite(x); day <- close[ok] %/% 86400; s <- tapply(x[ok], day, sum); n <- tapply(x[ok], day, length)
  set.seed(1); b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) })
  c(mean = sum(s) / sum(n), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}

# The registered pass rule: at least min_trades trades; the mean profit per contract has a 95% interval above 0;
# it is above 0 at the next minute's quote; and above 0 in each half.
ladder_verdict <- function(t, o = ladder_settings) {
  split <- as.numeric(as.POSIXct(o$split, tz = "UTC")); n <- sum(is.finite(t$profit))
  all <- if (n) by_day(t$profit, t$close, o$draws) else c(mean = NA, low = NA, high = NA)
  late <- mean(t$profit_next, na.rm = TRUE)
  halves <- c(first = mean(t$profit[t$close < split], na.rm = TRUE), second = mean(t$profit[t$close >= split], na.rm = TRUE))
  list(trades = n, all = all, late = late, halves = halves,
       pass = n >= o$min_trades && isTRUE(all[["low"]] > 0) && isTRUE(late > 0) && all(is.finite(halves) & halves > 0))
}
