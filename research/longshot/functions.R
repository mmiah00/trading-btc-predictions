# The hourly longshot test (plan Section 3.5): does buying NO on upside strikes priced 2 to 35 cents pay after fees?
# Registered as b_longshot_taker in research/registry/features.csv before any of these prices were looked at.
suppressMessages(library(dplyr))

longshot_settings <- list(
  from = "2026-02-01", to = "2026-11-01",       # registered period: events settling after `from`, up to `to`
  confirm_to = "2026-12-01",                    # the confirmation stretch (research/registry/holdout.csv), used once
  left = c(30, 15),                             # minutes before settlement, as in paper trading
  low = 0.02, high = 0.35,                      # YES mid range that qualifies
  bands = c(0.02, 0.10, 0.20, 0.35),            # for the report only
  reach_below = 0.5, reach_above = 3.5,         # strikes downloaded, in trailing widths around BTC's price
  draws = 2000
)

# The fee Kalshi charges on one order of n contracts at `price`, per contract: 7% of n p(1 - p), rounded up to $0.0001
# (Kalshi's rule for direct members, docs.kalshi.com Fee Rounding; a demo fill matched it). First registered as rounded
# up to the cent, which is not Kalshi's rule; corrected on December 27, 2026, before the test ran.
fee <- function(price, n = 1) ceiling(round(700 * n * price * (1 - price), 6)) / 10000 / n

# BTC's price and a trailing width (standard deviation over `left` minutes, from the previous day's one-minute moves)
# at each checkpoint, from Coinbase and Bitstamp candles. Only used to choose which strikes to download.
#   m: minutes (start, price), from load_minutes(). closes: settlement times.
trailing_width <- function(m, closes, left) {
  r2 <- c(NA, diff(log(m$price)))^2; ok <- !is.na(r2); cs <- cumsum(ifelse(ok, r2, 0)); cn <- cumsum(ok)
  bind_rows(lapply(left, function(h) {
    i <- match(closes - 60 * h - 60, m$start)        # the last full minute before the checkpoint
    j <- pmax(i - 1440, 1)
    v <- (cs[i] - cs[j]) / pmax(cn[i] - cn[j], 1)
    tibble(close = closes, left = h, spot = m$price[i], sd = m$price[i] * sqrt(v * h))
  }))
}
longshot_strikes <- function(strikes, spot, sd, o = longshot_settings)
  strikes[strikes > spot - o$reach_below * sd & strikes <= spot + o$reach_above * sd]

# The quote at each checkpoint (the last one-minute candle at most 3 minutes old) and one minute later.
#   candles: event, close, ticker, strike, won, end, bid, ask (dollars; NA where a side is empty)
longshot_quotes <- function(candles, o = longshot_settings) {
  bind_rows(lapply(o$left, function(h) {
    at <- function(shift) candles |> filter(end <= close - 60 * h + shift, end > close - 60 * h + shift - 180) |>
      arrange(end) |> group_by(ticker) |> slice_tail(n = 1) |> ungroup()
    at(0) |> mutate(left = h) |> select(event, close, ticker, strike, won, left, bid, ask) |>
      left_join(at(60) |> select(ticker, bid_next = bid, ask_next = ask), by = "ticker")
  }))
}

# Every qualifying strike and checkpoint, with the profit per contract of buying one NO at the NO ask (1 - YES bid),
# paying the one-contract fee, and holding to settlement. `profit_next` prices the same trade a minute later.
longshot_trades <- function(q, o = longshot_settings) {
  q |> mutate(mid = (bid + ask) / 2) |>
    filter(!is.na(bid), !is.na(ask), mid >= o$low, mid <= o$high) |>
    mutate(no_price = 1 - bid, cost = no_price + fee(no_price), profit = (1 - won) - cost,
           cost_next = ifelse(is.na(bid_next), NA, 1 - bid_next + fee(1 - bid_next)), profit_next = (1 - won) - cost_next,
           band = cut(mid, o$bands, include.lowest = TRUE, labels = c("2-10c", "10-20c", "20-35c")),
           day = format(as.POSIXct(close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d"))
}

# Mean with a 95% interval, resampling whole days (strikes and hours within a day share BTC's path).
by_day <- function(x, day, draws = longshot_settings$draws) {
  ok <- is.finite(x); s <- tapply(x[ok], day[ok], sum); n <- tapply(x[ok], day[ok], length)
  if (!length(s)) return(c(mean = NA, low = NA, high = NA))
  set.seed(1); b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) })
  c(mean = sum(s) / sum(n), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}

# The registered rule. Main period: interval above 0, estimate above 0 a minute later and in each half.
# Confirmation stretch: estimate above 0.
longshot_verdict <- function(t, confirm = FALSE, split = "2026-07-01") {
  all <- by_day(t$profit, t$day)
  if (confirm) return(list(passes = isTRUE(all[1] > 0), all = all))
  later <- by_day(t$profit_next, t$day)
  first <- by_day(t$profit[t$day < split], t$day[t$day < split]); second <- by_day(t$profit[t$day >= split], t$day[t$day >= split])
  list(passes = isTRUE(all[2] > 0 && later[1] > 0 && first[1] > 0 && second[1] > 0), all = all, later = later, first = first, second = second)
}
