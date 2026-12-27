# The full prediction: where BTC will settle (center), how uncertain that is (width), and whether to buy.
source("research/history/history.R"); source("research/volatility/functions.R")
suppressMessages(library(pricingcore))
model_settings <- list(vol = "har_volume", nu = 5, max_shift = 0.5, buffer = 0.01, min_cost = 0.05, max_cost = 0.95,
                       holdout = "2026-11-01", train_months = 12,
                       near = 0.5,         # strikes closer than this many Kalshi widths are not traded until a speed or direction test passes (Decision 4)
                       bankroll = 25,      # dollars in the account (Decision 69)
                       fixed = 1,          # at $25, one contract per trade (Decision 73); NULL sizes by Kelly instead, for a larger account
                       kelly = 0.25,       # share of the Kelly stake when fixed is NULL (Section 12)
                       event_cap = 0.04)   # most that can be lost on one event, as a share of the bankroll: $1 of $25
fee <- function(price, n) ceiling(round(7 * n * price * (1 - price), 6)) / 100 / n

# Direction inputs, fixed before testing. All are known at the moment of the forecast.
#   ret_*    return over the past 5 min to 1 day, in units of typical moves
#   flow_*   share of volume traded in rising minutes minus falling ones
#   high/low distance from the past day's high and low
#   gap      Coinbase minus Bitstamp, against its usual level over the past hour
direction_inputs <- function(m, d) {
  p <- log(m$price); n <- length(p); r <- c(NA, diff(p)); r2 <- cums(r^2); at <- d$now
  back <- function(k) { i <- at - k; ifelse(i > 0, p[at] - p[pmax(i, 1)], NA) / sqrt(pmax(window_sum(r2, at, 1440) / 1440, 1e-10) * k) }
  vol <- m$cb_volume + m$bs_volume; sv <- cums(ifelse(is.na(r), NA, sign(r) * vol)); av <- cums(ifelse(is.na(r), NA, vol))
  flow <- function(k) window_sum(sv, at, k) / pmax(window_sum(av, at, k), 1e-6)
  # Highest and lowest over the past day, from 5-minute blocks for speed.
  b <- (seq_len(n) - 1) %/% 5 + 1; hi <- as.numeric(tapply(p, b, max, na.rm = TRUE)); lo <- as.numeric(tapply(p, b, min, na.rm = TRUE))
  hi[!is.finite(hi)] <- NA; lo[!is.finite(lo)] <- NA
  k <- at %/% 5                                  # last block fully in the past
  roll <- function(x, f) { e <- stats::embed(c(rep(NA, 287), x), 288); f(e) }
  top <- roll(hi, function(e) do.call(pmax, c(as.data.frame(e), na.rm = TRUE))); bottom <- roll(lo, function(e) do.call(pmin, c(as.data.frame(e), na.rm = TRUE)))
  day_sd <- sqrt(pmax(window_sum(r2, at, 1440), 1e-8)); ok <- k >= 1; k[!ok] <- 1
  g <- log(m$coinbase / m$bitstamp); gap <- g[at] - window_sum(cums(g), at, 60) / 60
  cbind(ret_5 = back(5), ret_15 = back(15), ret_60 = back(60), ret_240 = back(240), ret_1440 = back(1440), flow_5 = flow(5), flow_15 = flow(15), flow_60 = flow(60),
        high = ifelse(ok, pmin(p[at] - top[k], 0) / day_sd, NA), low = ifelse(ok, pmax(p[at] - bottom[k], 0) / day_sd, NA), gap = pmin(pmax(coalesce(gap, 0) * 1e4, -20), 20))
}

# Regression of the standardized outcome on the inputs. The prediction is a shift of the center, in widths.
fit_direction <- function(x, z, rows) {
  rows <- rows[complete.cases(x[rows, , drop = FALSE], z[rows])]
  list(b = .lm.fit(cbind(1, x[rows, , drop = FALSE]), pmin(pmax(z[rows], -4), 4))$coefficients)
}
apply_direction <- function(f, x, o = model_settings) { s <- drop(cbind(1, x) %*% f$b); pmin(pmax(ifelse(is.na(s), 0, s), -o$max_shift), o$max_shift) }

# Walk-forward direction forecasts for every checkpoint, refitted each month on earlier months only.
walk_direction <- function(x, d, columns = colnames(x), o = model_settings) {
  z <- log(d$settle / d$spot) / sqrt(d$var); out <- rep(NA_real_, nrow(d))
  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
  for (mo in sort(unique(month))[-seq_len(o$train_months)]) for (h in unique(d$left)) {
    tr <- which(month < mo & d$left == h); te <- which(month == mo & d$left == h)
    if (length(te)) out[te] <- apply_direction(fit_direction(x[, columns, drop = FALSE], z, tr), x[te, columns, drop = FALSE], o)
  }
  out
}
shifted_score <- function(d, shift, nu = model_settings$nu) log_score(d$settle, d$spot * exp(shift * sqrt(d$var)), d$var, nu)

# Chooses what to buy, if anything, and how many. A strike is worth buying when our probability beats its full cost
# by the buffer. All strikes in an hour are one bet on BTC, so at most one is chosen.
#   d: strike, bid, ask (YES prices in dollars; NA where a side is empty) and model_yes, the model's chance of ending above.
#   trust: how far to move from Kalshi's mid toward the model, p = mid + trust * (model - mid) (Decision 50).
#   allowed: strikes that may be traded.
# Kalshi rounds the fee up to the cent on each order, so one contract pays the most per contract. The choice is made at
# that cost; with more contracts the fee is spread thinner, and `cost` is then the cost per contract for the number bought.
pick_trade <- function(d, trust = 1, allowed = TRUE, o = model_settings, bankroll = o$bankroll) {
  d$mid <- (coalesce(d$bid, 0) + coalesce(d$ask, 1)) / 2; d$p <- d$mid + trust * (d$model_yes - d$mid)
  yes <- d$ask + fee(d$ask, 1); no <- 1 - d$bid + fee(d$bid, 1)
  up <- coalesce(d$p - yes, -Inf) > coalesce(1 - d$p - no, -Inf)
  d$side <- ifelse(up, "YES", "NO"); d$cost <- ifelse(up, yes, no); d$p_win <- ifelse(up, d$p, 1 - d$p); d$edge <- d$p_win - d$cost
  ok <- !is.na(d$edge) & d$edge > o$buffer & d$cost >= o$min_cost & d$cost <= o$max_cost & rep_len(allowed, nrow(d))
  growth <- ifelse(ok, d$p_win * log(d$p_win / d$cost) + (1 - d$p_win) * log((1 - d$p_win) / (1 - d$cost)), -Inf)
  best <- ok & seq_along(ok) == which.max(growth)
  d$contracts <- ifelse(best, size_trade(d$p_win, d$cost, bankroll, o), 0); d$buy <- d$contracts > 0
  price <- ifelse(up, d$ask, 1 - d$bid)
  d$cost <- ifelse(d$buy, price + fee(price, pmax(d$contracts, 1)), d$cost); d$edge <- d$p_win - d$cost
  d
}

# How many contracts, never more than event_cap of the bankroll at risk (Section 12). At $25 (Decision 73), a fixed
# number: quarter Kelly is under one contract for most edges, so it would only decide between one contract and none.
# With fixed = NULL, a quarter of the Kelly stake rounded to whole contracts, for when the bankroll has grown.
#   cost: per contract, including the fee for one contract. The edge rule (buffer) is applied before this, in pick_trade.
size_trade <- function(p_win, cost, bankroll = o$bankroll, o = model_settings) {
  n <- if (is.null(o$fixed)) round(bankroll * o$kelly * (p_win - cost) / (1 - cost) / cost) else ifelse(p_win > cost, o$fixed, 0)
  pmax(0, pmin(n, floor(bankroll * o$event_cap / cost)))
}
decide <- function(strikes, bid, ask, center, width, trust = 1, o = model_settings, nu = o$nu, allowed = TRUE)
  pick_trade(tibble(strike = strikes, bid, ask, model_yes = shape_cdf((center - strikes) / width, nu)), trust, allowed, o)

# Strikes far enough from Kalshi's own center to trade, in Kalshi's widths (Decision 4). Unknown distance: not allowed.
tradeable <- function(z, o = model_settings) is.finite(z) & abs(z) >= o$near

# The trust weight with the lowest log loss, for p = mid + w * (model - mid) with w from 0 to 1.
fit_trust <- function(won, model_yes, bid, ask) {
  mid <- (coalesce(bid, 0) + coalesce(ask, 1)) / 2; k <- is.finite(model_yes) & is.finite(won)
  loss <- function(w) { p <- pmin(pmax(mid[k] + w * (model_yes[k] - mid[k]), 0.001), 0.999); -mean(won[k] * log(p) + (1 - won[k]) * log(1 - p)) }
  optimize(loss, c(0, 1))$minimum
}

# Variance from now to `close`, from the saved model and recent minutes. The model is fitted for 60, 30, 15, and
# 5 minutes ahead; times in between are interpolated.
live_variance <- function(model, m, close, o = model_settings) {
  left <- round((close - (max(m$start) + 60)) / 60)
  if (left < 5 || left > 60) stop("the model covers 5 to 60 minutes before settlement; this is ", left)
  ahead <- tibble(start = max(m$start) + 60 * seq_len(left)); m <- bind_rows(m, ahead)
  d <- tibble(close, settle = NA_real_, end = nrow(m), left, now = nrow(m) - left)
  b <- vol_basics(m, d); x <- vol_features(b, model$season)
  hs <- sort(as.numeric(names(model$vol))); lo <- max(hs[hs <= left]); hi <- min(hs[hs >= left])
  one <- function(h) log(vol_apply(setNames(model$vol[as.character(h)], left), x, b$d, 1)[[o$vol]])
  w <- if (hi == lo) 0 else log(left / lo) / log(hi / lo)
  exp((1 - w) * one(lo) + w * one(hi))
}

# Width and tail correction, fitted on the settlement log score separately for each horizon and for
# weekdays and weekends (New York time). On unseen months it helped only on weekends, where BTC usually moves
# less than its volatility suggests but sometimes much more, so only weekends are corrected.
#   scale   multiplies the width; nu sets the tails (lower is fatter, with a narrower middle)
day_type <- function(close) ifelse(as.POSIXlt(as.POSIXct(close - 1, origin = "1970-01-01", tz = "America/New_York"))$wday %in% c(0, 6), "weekend", "weekday")
fit_calibration <- function(d, var = d$var, min_rows = 500, types = "weekend") {
  d$type <- day_type(d$close); out <- expand.grid(left = sort(unique(d$left)), type = c("weekday", "weekend"), stringsAsFactors = FALSE)
  out$scale <- 1; out$nu <- 5
  for (i in seq_len(nrow(out))) {
    k <- d$left == out$left[i] & d$type == out$type[i] & is.finite(var) & is.finite(d$settle)
    if (!out$type[i] %in% types || sum(k) < min_rows) next
    s <- d$settle[k]; p <- d$spot[k]; v <- var[k]
    b <- optim(c(1, 5), function(x) -mean(log_score(s, p, v * x[1]^2, x[2])), method = "L-BFGS-B", lower = c(.7, 2.5), upper = c(1.3, 30))$par
    out$scale[i] <- b[1]; out$nu[i] <- b[2]
  }
  out
}
# Scale and nu for each row. Times between the fitted horizons are interpolated, as the variance is.
calibration_for <- function(cal, left, close) {
  type <- day_type(close); hs <- sort(unique(cal$left))
  one <- function(h, t, field) cal[[field]][cal$left == h & cal$type == t]
  t(mapply(function(l, t) {
    l <- min(max(l, min(hs)), max(hs)); lo <- max(hs[hs <= l]); hi <- min(hs[hs >= l]); w <- if (hi == lo) 0 else log(l / lo) / log(hi / lo)
    c(scale = exp((1 - w) * log(one(lo, t, "scale")) + w * log(one(hi, t, "scale"))), nu = (1 - w) * one(lo, t, "nu") + w * one(hi, t, "nu"))
  }, left, type))
}
# Share of settlements a correct width puts within one width of the center.
inside_expected <- function(nu) 2 * pt(sqrt(nu / (nu - 2)), nu) - 1
