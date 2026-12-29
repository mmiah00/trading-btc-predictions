# The backtest behind the go-live check (Decision 54), and the questions it answers: what paper trading's rule would
# have made on Kalshi's past prices, how often its trades won, and whether the model's chances of BTC ending above
# a strike come true as often as it says. Shared by the notebook (research/backtest/backtest.ipynb), golive.R,
# download.R and the tests.
source("research/model/functions.R"); source("research/market_test/functions.R"); source("research/calendar/calendar.R")

# Fixed on December 29, 2026, before any of the go-live stretch's results were looked at.
backtest_settings <- list(
  golive_from = "2026-12-01", golive_to = "2026-12-29",  # Decision 72's go-live stretch: events settling after `from`, up to `to` (UTC)
  left = c(30, 15),                                       # paper trading decides 30 and 15 minutes before settlement
  test_left = c(30, 15, 5),                               # quotes kept, as in the market test
  calib_from = "2025-01-01", calib_to = "2026-11-01",     # the all-hours check of the model's chances
  strike_step = 250,                                      # strikes $250 apart, as Kalshi listed them through 2026
  bins = c(0, .02, .05, .1, .2, .3, .4, .5, .6, .7, .8, .9, .95, .98, 1)
)
day_ts <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))
month_of <- function(close) format(as.POSIXct(close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")

# Kalshi settles on its own index, which runs a few dollars from the Coinbase and Bitstamp average the history (and so
# the backtest) centers on: Kalshi's value minus the exchanges' final-minute average was -$6.94 in 2024 and +$3.53 in
# 2026. Paper trading centers on the index itself, so the backtest adds this gap, each month's measured over the 90
# days before the month starts.
#   hours: from load_hours() (official, value, estimate)
center_offset <- function(close, hours, days = 90) {
  start <- day_ts(paste0(month_of(close), "-01")); u <- unique(start)
  o <- vapply(u, function(s) {
    k <- hours$official & hours$close < s & hours$close >= s - days * 86400
    mean(hours$value[k] - hours$estimate[k], na.rm = TRUE)
  }, 0)
  o[match(start, u)]
}
# Rows from build_tests with the center moved by `shift` dollars, and the model's chances repriced from it.
recenter <- function(d, shift) {
  d$spot <- d$spot + shift; z <- (d$spot - d$strike) / (d$spot * sqrt(d$var)); nu <- rep_len(if (is.null(d$nu)) test_settings$nu else d$nu, nrow(d))
  d$p_model <- NA_real_
  for (u in unique(nu)) { k <- nu == u; d$p_model[k] <- shape_cdf(z[k], u) }
  d
}

# TRUE where a CPI report, jobs report or FOMC statement or press conference falls in the hour before `close`.
# Paper trading skips those hours (model version 4).
in_release_hour <- function(close, releases = load_releases()) {
  t <- sort(releases$time); before <- function(x) findInterval(x, t, left.open = TRUE)   # releases strictly before x
  before(close) - before(close - 3600) > 0
}

# Each month's trust weight from earlier months only, fitted as research/model/trust.R fits it: on strikes far enough
# from Kalshi's center to trade, at both decision times. The first `first` months only train.
walk_trust <- function(d, first = test_settings$train_months, o = model_settings) {
  month <- month_of(d$close); fit_rows <- d$left %in% backtest_settings$left & tradeable(d$z, o)
  d$w <- NA_real_
  for (m in sort(unique(month[fit_rows]))[-seq_len(first)]) {
    tr <- fit_rows & month < m; d$w[month == m] <- fit_trust(d$won[tr], d$p_model[tr], d$bid[tr], d$ask[tr])
  }
  d
}

# Paper trading's rule (model version 6) on rows from build_tests that carry a trust weight `w`. At each event and
# decision time it buys at most one strike, one contract, when the trusted chance beats the full cost (fee included)
# by a cent, never within half a Kalshi width of Kalshi's own center or in an hour with a scheduled release. Held to
# settlement. Returns one row per trade:
#   won_trade    1 if the side bought won
#   profit       per contract, after the fee: won_trade - cost
#   late_profit  the same decision bought at the next minute's quote, if it was still worth buying (else NA)
paper_rule <- function(d, releases = load_releases(), o = model_settings) {
  d <- d[d$left %in% backtest_settings$left & is.finite(d$w), ]
  d$allowed <- tradeable(d$z, o) & !in_release_hour(d$close, releases)
  d$model_yes <- d$p_model
  groups <- split(seq_len(nrow(d)), paste(d$event, d$left))
  t <- bind_rows(lapply(groups, function(i) { r <- pick_trade(d[i, ], d$w[i[1]], d$allowed[i], o); r[r$buy, ] }))
  if (!nrow(t)) return(t)
  t$won_trade <- ifelse(t$side == "YES", t$won, 1 - t$won)
  t$profit <- t$won_trade - t$cost
  price <- ifelse(t$side == "YES", t$ask_next, 1 - t$bid_next); late <- price + fee(price, t$contracts)
  t$late_profit <- ifelse(is.finite(late) & t$p_win - late > o$buffer, t$won_trade - late, NA)
  t$band <- ifelse(t$cost >= 0.5, "favorite (50\u00a2 or more)", "long shot (under 50\u00a2)")
  t |> arrange(close, -left)
}

# How a set of trades did. Intervals are 95% and resample whole events, since both decision times of an event bet
# on the same settlement.
#   hit_rate    share of trades that won
#   expected    the average chance (trusted) the model gave the side it bought: the hit rate it predicted
#   breakeven   the average full cost: the hit rate needed to break even
#   cents       profit per contract after fees
#   late_cents  the same decisions bought a minute later, where still worth it
trade_summary <- function(t) {
  if (!nrow(t)) return(tibble(trades = 0L))
  h <- by_event(t$won_trade, t$event); p <- by_event(t$profit, t$event); late <- t[!is.na(t$late_profit), ]
  tibble(trades = nrow(t), events = n_distinct(t$event), wins = as.integer(sum(t$won_trade)),
         hit_rate = h[["mean"]], hit_low = h[["low"]], hit_high = h[["high"]], expected = mean(t$p_win), breakeven = mean(t$cost),
         cents = 100 * p[["mean"]], cents_low = 100 * p[["low"]], cents_high = 100 * p[["high"]],
         dollars = sum(t$profit * t$contracts), late_cents = if (nrow(late)) 100 * mean(late$late_profit) else NA_real_)
}
summarise_by <- function(t, ...) t |> group_by(...) |> group_modify(~ trade_summary(.x)) |> ungroup()

# The largest fall from a running peak of cumulative profit, in dollars.
max_drawdown <- function(profit) { x <- cumsum(profit); max(cummax(pmax(x, 0)) - x) }

# Scores for chances of ending above a strike. Lower is better for Brier and log loss.
#   called_right  share where the side given over 50% happened (a rough measure: far strikes are easy)
brier <- function(p, y) (p - y)^2
prob_scores <- function(p, won) tibble(prices = length(p), brier = mean(brier(p, won)), log_loss = mean(log_loss(p, won)),
                                       called_right = mean((p > 0.5) == (won == 1)))
# The same, for each probability column against the first (Kalshi's), with 95% intervals over events.
#   d: event, won, and one column per name in `cols`
compare_probs <- function(d, cols) {
  base <- d[[cols[1]]]
  bind_rows(lapply(cols, function(cl) {
    p <- d[[cl]]; s <- prob_scores(p, d$won); b <- by_event(brier(p, d$won) - brier(base, d$won), d$event)
    tibble(chance = cl, s, brier_vs_first = b[["mean"]], low = b[["low"]], high = b[["high"]])
  }))
}

# Does the model add anything to Kalshi's price? A forecast-encompassing test (Fair and Shiller 1990), fitted two ways:
#   regression  logit(chance) = logit(mid) + w (logit(model) - logit(mid)) + c, by logistic regression
#   trust       mid + w (model - mid) with the lowest log loss, as paper trading fits it (fit_trust)
# w = 0 means Kalshi's mid already holds everything the model knows; w = 1 means the reverse. Both are fitted on all the
# rows at once, with hindsight. Intervals are 95% and resample whole events.
#   d: rows with event, won, p_model, bid, ask (an empty side counts as 0 or 1, as in fit_trust)
encompassing <- function(d, draws = 300) {
  d <- d[is.finite(d$p_model) & is.finite(d$won), ]
  mid <- (coalesce(d$bid, 0) + coalesce(d$ask, 1)) / 2; off <- logit(mid); x <- cbind(1, logit(d$p_model) - off)
  est <- function(i) c(suppressWarnings(glm.fit(x[i, ], d$won[i], offset = off[i], family = binomial()))$coefficients[2],
                       fit_trust(d$won[i], d$p_model[i], d$bid[i], d$ask[i]))
  ev <- split(seq_len(nrow(d)), d$event); e <- est(seq_len(nrow(d)))
  set.seed(1); b <- replicate(draws, est(unlist(ev[sample.int(length(ev), replace = TRUE)], use.names = FALSE)))
  q <- function(k, p) unname(quantile(b[k, ], p))
  tibble(rows = nrow(d), events = length(ev), regression = e[[1]], regression_low = q(1, .025), regression_high = q(1, .975),
         trust = e[[2]], trust_low = q(2, .025), trust_high = q(2, .975))
}

# Reliability: group predictions by the chance given, then compare with how often it happened. A perfect forecast
# has happened = said in every bin. The interval resamples events (strikes in an event settle together).
reliability <- function(p, won, event, bins = backtest_settings$bins) {
  b <- cut(p, bins, include.lowest = TRUE)
  bind_rows(lapply(levels(b), function(l) {
    k <- which(b == l); if (!length(k)) return(NULL)
    v <- if (n_distinct(event[k]) >= 10) by_event(won[k], event[k], 500) else c(mean = mean(won[k]), low = NA, high = NA)
    tibble(bin = l, prices = length(k), said = mean(p[k]), happened = v[["mean"]], low = v[["low"]], high = v[["high"]])
  }))
}

# The model's chance of ending above every $250 strike within 1.6 of its widths of BTC, at each forecast, and whether
# the settlement did. No Kalshi prices needed, so it covers every hour.
#   f: close, left, spot, settle, var (variance to settlement, weekend scale included), nu
virtual_strikes <- function(f, step = backtest_settings$strike_step, reach = test_settings$reach) {
  sd <- f$spot * sqrt(f$var); lo <- ceiling((f$spot - reach * sd) / step); hi <- floor((f$spot + reach * sd) / step)
  n <- pmax(hi - lo + 1, 0); i <- rep(seq_len(nrow(f)), n); strike <- (sequence(n) - 1 + rep(lo, n)) * step
  x <- tibble(event = f$close[i], close = f$close[i], left = f$left[i], strike, z = (f$spot[i] - strike) / sd[i], nu = f$nu[i],
              won = as.numeric(f$settle[i] > strike))
  x$p <- NA_real_
  for (u in unique(x$nu)) { k <- x$nu == u; x$p[k] <- shape_cdf(x$z[k], u) }
  x
}

# Kalshi's one-minute quotes from a candlestick reply, from either tier: the regular API names prices `close_dollars`
# (strings) and the historical one `close`. Empty sides become NA.
parse_candles <- function(body) {
  x <- jsonlite::fromJSON(body)$candlesticks; if (!NROW(x)) return(NULL)
  side <- function(s, empty) {
    v <- suppressWarnings(as.numeric(if (!is.null(x[[s]]$close_dollars)) x[[s]]$close_dollars else x[[s]]$close))
    if (length(v) != nrow(x)) v <- rep(NA_real_, nrow(x))              # a side that was empty all hour
    v[v %in% empty] <- NA; v
  }
  vol <- if (!is.null(x$volume_fp)) x$volume_fp else x$volume
  tibble(end = as.numeric(x$end_period_ts), bid = side("yes_bid", 0), ask = side("yes_ask", 1), volume = suppressWarnings(as.numeric(vol)))
}
