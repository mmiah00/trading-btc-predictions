# Spike study: after a sharp BTC move, do Kalshi's prices go past fair value and come back (idea 1), and does Kalshi's
# width stay too wide (idea 3)? An exploration of February to October 2026, not a registered test: it decides whether
# either idea is worth registering and confirming once on November. Uses data already downloaded: BTC minutes, the
# market test's one-minute candles (strikes near the money, the whole hour) and E9's (strikes above BTC's price,
# 13 to 35 minutes before settlement, every event).
source("research/backtest/functions.R"); source("research/ladder/functions.R")

spike_settings <- list(
  from = "2026-02-01", to = "2026-11-01",  # events settling after `from`, up to `to`; November stays unseen
  window = 5,                              # minutes a move is measured over
  thresholds = c(3, 4, 5),                 # jump sizes, in standard deviations of a `window`-minute move
  vol_minutes = 1440,                      # the standard deviation comes from the day before the move starts
  gap = 10,                                # a jump counts only if there was none in the 10 minutes before
  quiet = c(0.3, 1),                       # comparison: one random minute per event with a move this size
  ladder_left = c(12, 55),                 # minutes before settlement a jump may end, for Kalshi's fitted curve
  longshot_left = c(15, 34),               # ... and for the long shots, whose candles run 13 to 35 minutes before
  after = -5:10,                           # minutes around the jump that are tracked
  base = c(-12, -3),                       # Kalshi's usual gap from BTC's price, from these minutes before the jump
  low = 0.02, high = 0.35,                 # long shots: YES mid in this range, as in E9
  nu = 5,                                  # Kalshi's fitted curve, as in the market test
  draws = 1000
)

# Each minute's move over the last `window` minutes, in standard deviations: the move's log return divided by the
# standard deviation of one-minute returns over the `vol_minutes` before the window starts, times sqrt(window).
#   m: from load_minutes() (start, price), one row per minute
spike_moves <- function(m, o = spike_settings) {
  lp <- log(m$price); r <- c(NA, diff(lp)); ok <- is.finite(r); x <- ifelse(ok, r, 0)
  back <- function(v, w) c(rep(NA, w), head(v, -w))
  n <- cumsum(ok); s1 <- cumsum(x); s2 <- cumsum(x^2); k <- o$window; w <- o$vol_minutes
  count <- back(n, k) - back(n, k + w); a <- back(s1, k) - back(s1, k + w); b <- back(s2, k) - back(s2, k + w)
  sigma <- sqrt(pmax(b / count - (a / count)^2, 0)); sigma[!(count >= 0.7 * w)] <- NA
  tibble(end = m$start + 60, price = m$price, sigma, move = (lp - back(lp, k)) / (sigma * sqrt(k)))
}

# Row i - j of a table with one row per minute, or NA where that is before its first row or i is unknown. (An index of
# plain NA would be read as TRUE for every row.)
rows_back <- function(i, j) { k <- as.integer(i - j); k[is.na(k) | k < 1] <- NA_integer_; k }

# The first jump in each event: the earliest minute between `left` minutes before settlement whose move is at least
# `thr`, with no such move in the `gap` minutes before it. s is the jump's direction.
#   moves: from spike_moves(); closes: the events' settlement times
first_jumps <- function(moves, closes, thr, left, o = spike_settings) {
  mins <- seq(left[2], left[1])
  d <- tibble(close = rep(closes, each = length(mins)), left0 = rep(mins, length(closes))) |> mutate(end = close - 60 * left0)
  i <- match(d$end, moves$end); d$move <- moves$move[i]
  big <- is.finite(moves$move) & abs(moves$move) >= thr
  before <- Reduce(`|`, lapply(seq_len(o$gap), function(j) coalesce(big[rows_back(i, j)], FALSE)))
  d[is.finite(d$move) & abs(d$move) >= thr & !before, ] |> group_by(close) |> slice_min(end, n = 1, with_ties = FALSE) |>
    ungroup() |> mutate(s = sign(move))
}

# For comparison, one random minute per event whose move is between the `quiet` sizes.
quiet_minutes <- function(moves, closes, left, o = spike_settings, seed = 1) {
  mins <- seq(left[2], left[1])
  d <- tibble(close = rep(closes, each = length(mins)), left0 = rep(mins, length(closes))) |> mutate(end = close - 60 * left0)
  d$move <- moves$move[match(d$end, moves$end)]
  set.seed(seed)
  d[is.finite(d$move) & abs(d$move) > o$quiet[1] & abs(d$move) < o$quiet[2], ] |> group_by(close) |> slice_sample(n = 1) |>
    ungroup() |> mutate(s = sign(move))
}

# Kalshi's fitted curve (center and width, in dollars) at every minute of every event.
#   candles: event, close, strike, end, bid, ask (YES prices in dollars; NA where a side is empty)
kalshi_ladders <- function(candles, o = spike_settings) {
  d <- candles |> mutate(left = (close - end) %/% 60) |> filter(left >= 0, left <= 59) |> mutate(id = close * 100 + left) |>
    arrange(id, strike)   # fit_ladders needs each moment's rows together
  f <- fit_ladders(d$id, d$strike, d$bid, d$ask, nu = o$nu)
  d |> distinct(id, event, close, left, end) |> inner_join(f |> filter(ok, !crossed) |> select(id, center = mean, width = sd), by = "id")
}

# Kalshi's curve around each jump, one row per jump and minute k (k = 0 is the minute the jump ends):
#   gap           Kalshi's center minus fair value, in Kalshi's widths, signed so that positive is past fair value in the
#                 jump's direction. Fair value is BTC's price plus Kalshi's usual gap from it before the jump (the
#                 median over the `base` minutes), which takes out the index's few dollars of difference from the history.
#   btc           BTC's move since the jump, in the jump's direction, in Kalshi's widths at the jump
#   width_change  log of Kalshi's width against 3 minutes before the jump, beyond what the time left alone explains
#   z             settlement minus Kalshi's center, in its widths (not signed)
#   z_signed      the same in the jump's direction; fair_signed is fair value minus Kalshi's center, likewise
#   ladders: from kalshi_ladders(); moves: from spike_moves(); hours: close, settle
center_study <- function(jumps, ladders, moves, hours, o = spike_settings) {
  ladders$S <- moves$price[match(ladders$end, moves$end)]; ladders$gap <- ladders$center - ladders$S
  key <- paste(ladders$close, ladders$end); at <- function(close, end) match(paste(close, end), key)
  pre <- sapply(seq(o$base[1], o$base[2]), function(k) ladders$gap[at(jumps$close, jumps$end + 60 * k)])
  pre <- matrix(pre, nrow = nrow(jumps))
  jumps$base <- apply(pre, 1, function(g) if (sum(is.finite(g)) >= 5) median(g, na.rm = TRUE) else NA_real_)
  j0 <- at(jumps$close, jumps$end); jumps$W0 <- ladders$width[j0]; jumps$S0 <- ladders$S[j0]
  jumps$W_before <- ladders$width[at(jumps$close, jumps$end - 180)]
  jumps <- jumps[is.finite(jumps$base) & is.finite(jumps$W0) & is.finite(jumps$S0), ]
  settle <- hours$settle[match(jumps$close, hours$close)]
  bind_rows(lapply(o$after, function(k) {
    j <- at(jumps$close, jumps$end + 60 * k); C <- ladders$center[j]; W <- ladders$width[j]
    tibble(close = jumps$close, left0 = jumps$left0, s = jumps$s, k = k,
           gap = jumps$s * (ladders$gap[j] - jumps$base) / W,
           btc = jumps$s * (ladders$S[j] - jumps$S0) / jumps$W0,
           width_change = log(W / jumps$W_before) - 0.5 * log((jumps$left0 - k) / (jumps$left0 + 3)),
           z = (settle - C) / W, z_signed = jumps$s * (settle - C) / W,
           fair_signed = jumps$s * (ladders$S[j] + jumps$base - C) / W)
  }))
}

# Is Kalshi's width right after a jump? With a right width, the mean of z^2 is 1 and the share of settlements beyond
# 1.5 widths is what the curve's shape says (11.1% for nu = 5).
width_check <- function(study, ks = c(0, 1, 2, 5), o = spike_settings) {
  study |> filter(k %in% ks, is.finite(z)) |> group_by(k) |>
    summarise(jumps = n(), mean_z2 = mean(z^2), beyond_1.5 = mean(abs(z) > 1.5), .groups = "drop") |>
    mutate(shape_says = 2 * (1 - shape_cdf(1.5, o$nu)))
}

# Long shots k minutes after each jump: every strike whose YES mid is between `low` and `high`, with
#   yes_minus_mid  how often YES settled, minus its mid (negative: YES was overpriced)
#   sell_at_ask    profit of selling one YES at the ask and holding to settlement (a resting order's fill, no fee,
#                  before any loss to being filled just before the price moves)
#   buy_no         profit of buying one NO at 1 minus the YES bid, paying the taker fee
#   candles: event, close, ticker, strike, won, end, bid, ask
longshots_after <- function(jumps, candles, k, o = spike_settings) {
  q <- candles |> mutate(left = (close - end) %/% 60, mid = (bid + ask) / 2) |> select(close, ticker, strike, won, left, bid, ask, mid)
  jumps |> mutate(left = left0 - k) |> inner_join(q, by = c("close", "left")) |>
    filter(is.finite(mid), mid >= o$low, mid <= o$high) |>
    mutate(yes_minus_mid = won - mid, sell_at_ask = ask - won, buy_no = bid - won - fee(bid))
}

# BTC alone: its move from the jump to the settlement, in the jump's direction, in widths of the past day's
# volatility over the time left. Positive: it kept going; negative: it came back.
continuation <- function(jumps, moves, hours) {
  i <- match(jumps$end, moves$end); settle <- hours$settle[match(jumps$close, hours$close)]
  jumps |> mutate(rest = s * log(settle / moves$price[i]) / (moves$sigma[i] * sqrt(left0))) |> filter(is.finite(rest))
}

# Average with a 95% interval resampling whole UTC days (hours in a day share BTC's path), as "+1.23 (+0.45 to +2.01)".
day_ci <- function(x, close, scale = 1, digits = 2, o = spike_settings) {
  b <- by_day(x, close, o$draws) * scale
  sprintf("%+.*f (%+.*f to %+.*f)", digits, b[1], digits, b[2], digits, b[3])
}
