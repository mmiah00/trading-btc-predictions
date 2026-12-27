# Compares our forecasts with Kalshi's past prices.
suppressMessages({ library(dplyr); library(pricingcore) })

# Fixed before looking at any prices.
test_settings <- list(
  from = "2026-02-01", to = "2026-11-01",     # $100 strikes throughout; later weeks stay unseen
  events = 1500, seed = 1,                    # a random sample, because downloading every event takes hours
  left = c(30, 15, 5),                        # hourly markets open only 60 minutes before the close
  reach = 1.6, nearest = 4,                   # strikes within this many widths of BTC, and at least this many
  model = "har_volume", nu = 5,
  buffer = 0.01, contracts = 100, train_months = 3
)

# Strikes to use at one moment, chosen only from what was known then.
pick_strikes <- function(strikes, spot, sd, o = test_settings) {
  gap <- abs(strikes - spot)
  sort(strikes[gap <= o$reach * sd | rank(gap, ties.method = "first") <= o$nearest])
}

# The events to test, in random order, so a partial download is still a fair sample.
sample_events <- function(forecasts, settlements, o = test_settings) {
  day <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))
  s <- settlements |> filter(close > day(o$from), close <= day(o$to), close %in% forecasts$close, startsWith(event, "KXBTCD-")) |> arrange(close)
  s <- s[!duplicated(s$close), ]
  set.seed(o$seed)
  s[sample.int(nrow(s), min(o$events, nrow(s))), ]
}

fee <- function(price, n) ceiling(round(7 * n * price * (1 - price), 6)) / 100 / n
logit <- function(p) qlogis(pmin(pmax(p, 0.001), 0.999))
log_loss <- function(p, y) { p <- pmin(pmax(p, 0.001), 0.999); -(y * log(p) + (1 - y) * log(1 - p)) }

# Average with a 95% interval, resampling whole events because strikes in one event settle together.
by_event <- function(x, event, draws = 1000) {
  ok <- is.finite(x); s <- tapply(x[ok], event[ok], sum); n <- tapply(x[ok], event[ok], length)
  set.seed(1); b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) })
  c(mean = sum(s) / sum(n), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}

# One row per event, minutes left, and strike: the quote at that moment, Kalshi's fitted curve, and our probabilities.
#   candles: event, close, strike, won, end, bid, ask (dollars; NA where a side is empty)
#   forecasts: close, left, spot, actual, our variance forecast `var`, and optionally our tail setting `nu`
build_tests <- function(candles, forecasts, o = test_settings) {
  out <- lapply(o$left, function(h) {
    f <- forecasts |> filter(left == h)
    quote_at <- function(shift) candles |> filter(end <= close - 60 * h + shift, end > close - 60 * h + shift - 180) |>
      arrange(end) |> group_by(event, strike) |> slice_tail(n = 1) |> ungroup()
    now <- quote_at(0); soon <- quote_at(60) |> select(event, strike, bid_next = bid, ask_next = ask)
    d <- now |> inner_join(f |> select(close, left, spot, actual, var, any_of("nu")), by = "close") |> left_join(soon, by = c("event", "strike"))
    d |> group_by(event) |> filter(strike %in% pick_strikes(strike, spot[1], spot[1] * sqrt(var[1]), o)) |> ungroup()
  })
  d <- bind_rows(out) |> arrange(close, left, strike) |> mutate(id = close * 100 + left)
  f <- fit_ladders(d$id, d$strike, d$bid, d$ask, nu = o$nu)
  d <- d |> inner_join(f |> filter(ok, !crossed) |> select(id, center = mean, width = sd), by = "id") |>
    mutate(var_market = (width / center)^2, z = (center - strike) / width, mid = (bid + ask) / 2)
  p <- function(center, var, nu = o$nu) {   # nu may differ by row (weekend correction)
    z <- (center - d$strike) / (center * sqrt(var)); nu <- rep_len(nu, length(z)); out <- numeric(length(z))
    for (u in unique(nu)) { k <- nu == u; out[k] <- shape_cdf(z[k], u) }
    out
  }
  ours <- if ("nu" %in% names(d)) d$nu else o$nu
  d$p_market <- p(d$center, d$var_market)
  d$p_model <- p(d$spot, d$var, ours)       # our center and our width
  d$p_width <- p(d$center, d$var, ours)     # Kalshi's center and our width: isolates volatility
  d$bucket <- cut(abs(d$z), c(0, .5, 1.5, Inf), c("near", "middle", "far"), include.lowest = TRUE)
  d
}

# Fits logit(p) = a * ours + b * Kalshi's + c on earlier months, then predicts the next. a and b cannot be negative.
fit_blend <- function(y, ours, market) {
  x <- cbind(logit(ours), logit(market), 1)
  loss <- function(b) { e <- drop(x %*% b); mean(log1p(exp(e)) - y * e) }
  slope <- function(b) { e <- drop(x %*% b); colMeans((plogis(e) - y) * x) }
  optim(c(0.5, 0.5, 0), loss, slope, method = "L-BFGS-B", lower = c(0, 0, -Inf))$par
}
add_blend <- function(d, ours = "p_width", o = test_settings) {
  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
  d$p_blend <- d$a <- NA_real_
  for (m in sort(unique(month))[-seq_len(o$train_months)]) for (h in o$left) {
    tr <- month < m & d$left == h; te <- month == m & d$left == h
    if (!any(te) || sum(tr) < 200) next
    b <- fit_blend(d$won[tr], d[[ours]][tr], d$p_market[tr])
    d$p_blend[te] <- plogis(b[1] * logit(d[[ours]][te]) + b[2] * logit(d$p_market[te]) + b[3]); d$a[te] <- b[1]
  }
  d
}

# Buys whichever side looks cheap by more than the buffer after the fee, and holds to settlement.
# Prices are from `delay` minutes after the decision. Returns profit per contract, NA where no trade.
trade <- function(d, p, delay = 0, o = test_settings) {
  bid <- if (delay) d$bid_next else d$bid; ask <- if (delay) d$ask_next else d$ask
  cost_yes <- ask + fee(ask, o$contracts); cost_no <- 1 - bid + fee(bid, o$contracts)
  # The decision uses the quotes at the time; the delayed price must still be good enough.
  want_yes <- p - (d$ask + fee(d$ask, o$contracts)) > o$buffer; want_no <- (1 - p) - (1 - d$bid + fee(d$bid, o$contracts)) > o$buffer
  yes <- want_yes & p - cost_yes > o$buffer; no <- want_no & (1 - p) - cost_no > o$buffer
  case_when(yes ~ d$won - cost_yes, no ~ (1 - d$won) - cost_no, TRUE ~ NA_real_)
}
