# Experiment E7-S (plan Sections 6.5 and 13): do order flow, book imbalance, and the exchanges' own prices predict
# the index over the next 1 to 60 seconds? Inputs are defined in research/registry/features.csv:
# s_flow, s_depth_imbalance, s_flow_depth, s_lead, and s_gap.
suppressMessages({ library(dplyr); library(arrow); library(glmnet); library(pricingcore) })

# Fixed before testing. Changing any of these makes a new variant (registry rule 2).
e7s_settings <- list(
  horizons = c(1, 5, 10, 30, 60),  # seconds ahead
  delay = 0.1,                      # the model's data stops this long before each decision
  late = 1,                         # the test is repeated with data this much older, to screen out stale prices
  flow = c(1, 5, 15, 60),           # seconds of trades in s_flow
  usual = 3600,                     # flow is compared with the past hour's volume
  stale = 10,                       # quotes older than this many seconds are left out, as in BRTI methodology v17.0
  min_venues = 3,                   # fewer fresh exchanges than this: no consolidated price
  index_stale = 5,                  # the last index value the model has must be at most this old
  index_gap = 2,                    # the index must have printed within this many seconds of the target time
  cap = 10, cap_bp = 50, cap_target = 30,
  block = 86400,                    # walk-forward: each day (UTC) is predicted from the days before it
  fit_every = 5,                    # models are fitted on every 5th second; neighbouring seconds overlap heavily
  boot = 3600,                      # intervals resample whole hours
  test_from = "2026-12-28",         # recordings before this build and check the code; they are not the test
  test_days = 14, holdout_days = 7, # evaluated on 2026-12-28 to 2027-01-10; 2027-01-11 to 2027-01-17 held out and used once
  draws = 1000,
  # The settlement-score part, fixed on Dec 27, 2026, before the evaluation days were recorded.
  checkpoints = list(`5 minutes` = 300, `1 minute` = 60, `in the window` = c(45, 30, 15, 5)),  # seconds before the close
  nu = 5,                           # Student-t shape of the settlement, as in the working model
  width_half_life = 1800,           # width: EWMA of the index sampled each minute (pricing core)
  version = "v1"                    # cached days are kept per version
)
venues <- c("bitstamp", "bullish", "coinbase", "cryptocom", "gemini", "kraken", "lmax")
e7s_groups <- function(o = e7s_settings) {
  g <- list(flow = paste0("s_flow_", o$flow), depth = "s_depth_imbalance", flow_depth = "s_flow_depth", lead = c("s_lead_1", "s_lead_5", "s_gap"))
  c(g, list(all = unlist(g, use.names = FALSE)))
}
cap <- function(x, k) pmin(pmax(x, -k), k)
bp <- function(a, b) 1e4 * log(a / b)
utc <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))

# Rows of a recorded table received from `from` to `to` (seconds since 1970), with the receive time t, sorted by t.
read_recorded <- function(dir, table, cols, from, to) {
  p <- file.path(dir, table); if (!dir.exists(p)) stop("no ", table, " table in ", dir, ": run research/convert/convert.R")
  days <- format(as.Date(as.POSIXct(c(from - 86400, to + 86400), origin = "1970-01-01", tz = "UTC")))  # files are filed by their start date
  x <- open_dataset(p) |> filter(date >= days[1], date <= days[2]) |> select(all_of(cols)) |> collect()
  x$t <- as.numeric(x$recv_ns %/% 1000L) / 1e6   # through microseconds, which a double holds exactly
  x <- x[x$t >= from & x$t < to, setdiff(names(x), "recv_ns")]; x[order(x$t), ]
}

# Recorded trades, quotes, and index values received from `from` to `to`.
load_e7s <- function(dir, from, to) {
  get <- function(table, cols) read_recorded(dir, table, cols, from, to)
  tr <- get("trade", c("recv_ns", "exchange", "trade_id", "size", "taker_side", "is_replay"))
  # Trades sent again on reconnecting are dropped, and so are LMAX's, which carry no side.
  tr <- tr[!tr$is_replay & !is.na(tr$taker_side) & tr$size > 0, ]; tr <- tr[!duplicated(tr[, c("exchange", "trade_id")]), ]
  tr$signed <- ifelse(tr$taker_side == "buy", tr$size, -tr$size)
  q <- get("quote", c("recv_ns", "exchange", "bid", "bid_size", "ask", "ask_size"))
  # A bad quote is kept, marked unusable, so the exchange drops out instead of falling back on an older quote.
  q$valid <- is.finite(q$bid) & is.finite(q$ask) & q$bid < q$ask & q$bid_size > 0 & q$ask_size > 0
  ix <- load_index(dir, from, to)
  list(trades = tr, quotes = split(q, factor(q$exchange, venues)), known = ix$known, path = ix$path,
       from = max(from, min(q$t[1], ix$known$t[1], Inf, na.rm = TRUE)), to = to)
}

# The relayed index alone. known: each value by when it was received (t) and its own timestamp (src). path: by src.
load_index <- function(dir, from, to) {
  ix <- read_recorded(dir, "kalshi_index_5hz", c("recv_ns", "source_ts_ms", "value"), from, to); ix <- ix[ix$value > 0, ]
  ix$src <- as.numeric(ix$source_ts_ms) / 1000
  path <- ix[order(ix$src, ix$t), ]; path <- path[!duplicated(path$src), c("src", "value")]
  list(known = ix[, c("t", "src", "value")], path = path)
}

# The median mid of the exchanges with a fresh, usable quote at each time `u`, and their summed best-quote sizes.
consolidated <- function(quotes, u, o = e7s_settings) {
  n <- length(u); M <- BS <- AS <- matrix(NA_real_, n, length(venues))
  for (v in seq_along(venues)) {
    q <- quotes[[venues[v]]]; if (is.null(q) || !nrow(q)) next
    j <- findInterval(u, q$t); ok <- j > 0; ok[ok] <- u[ok] - q$t[j[ok]] <= o$stale & q$valid[j[ok]]
    M[ok, v] <- (q$bid[j[ok]] + q$ask[j[ok]]) / 2; BS[ok, v] <- q$bid_size[j[ok]]; AS[ok, v] <- q$ask_size[j[ok]]
  }
  k <- rowSums(!is.na(M)); s <- matrix(M[order(row(M), M)], n, byrow = TRUE)   # each row sorted, missing values last
  i <- which(k > 0); med <- rep(NA_real_, n)
  med[i] <- (s[cbind(i, floor((k[i] + 1) / 2))] + s[cbind(i, ceiling((k[i] + 1) / 2))]) / 2
  list(mid = ifelse(k >= o$min_venues, med, NA), bid_size = ifelse(k >= o$min_venues, rowSums(BS, na.rm = TRUE), NA),
       ask_size = ifelse(k >= o$min_venues, rowSums(AS, na.rm = TRUE), NA), venues = k)
}

# Inputs at each decision time, from data received at least `delay` seconds earlier. `base` is the last index value
# the model has seen, which every prediction is measured from.
e7s_features <- function(x, times, o = e7s_settings, delay = o$delay) {
  u <- times - delay; tr <- x$trades
  cs <- c(0, cumsum(tr$signed)); ca <- c(0, cumsum(tr$size)); at <- function(c, w) c[findInterval(w, tr$t) + 1]
  net <- function(k) at(cs, u) - at(cs, u - k)
  usual <- (at(ca, u) - at(ca, u - o$usual)) / o$usual; usual[u - o$usual < x$from | usual <= 0] <- NA
  f <- tibble(time = times)
  for (k in o$flow) f[[paste0("s_flow_", k)]] <- cap(net(k) / (usual * k), o$cap)
  now <- consolidated(x$quotes, u, o); m1 <- consolidated(x$quotes, u - 1, o)$mid; m5 <- consolidated(x$quotes, u - 5, o)$mid
  f$s_depth_imbalance <- (now$bid_size - now$ask_size) / (now$bid_size + now$ask_size)
  f$s_flow_depth <- ifelse(is.na(usual), NA, cap(net(5) / ((now$bid_size + now$ask_size) / 2), o$cap))
  f$s_lead_1 <- cap(bp(now$mid, m1), o$cap_bp); f$s_lead_5 <- cap(bp(now$mid, m5), o$cap_bp)
  j <- findInterval(u, x$known$t); fresh <- j > 0; fresh[fresh] <- u[fresh] - x$known$t[j[fresh]] <= o$index_stale
  f$base <- ifelse(fresh, x$known$value[pmax(j, 1)], NA)
  f$s_gap <- cap(bp(now$mid, f$base), o$cap_bp)
  f$venues <- now$venues
  f
}

# The index k seconds after each decision, by the index's own clock, against `base`, in basis points.
e7s_targets <- function(x, times, base, o = e7s_settings) {
  p <- x$path; n <- nrow(p); y <- list()
  for (k in o$horizons) {
    w <- times + k; j <- findInterval(w, p$src); ok <- j > 0 & j < n
    ok[ok] <- p$src[j[ok] + 1] - p$src[j[ok]] <= o$index_gap & w[ok] - p$src[j[ok]] <= o$index_gap
    y[[paste0("y_", k)]] <- ifelse(ok, cap(bp(p$value[pmax(j, 1)], base), o$cap_target), NA)
  }
  as_tibble(y)
}

# One row per second from `from` to `to`, each block read with an extra hour before it for the flow inputs.
# Columns ending in _late are the same inputs from data `late` seconds old. They predict the same moves (y_*), so the
# check shows what is left of a signal for a slower system.
build_block <- function(dir, from, to, o = e7s_settings) {
  x <- load_e7s(dir, from - o$usual - 60, to + max(o$horizons) + 60)
  start <- max(from, ceiling(x$from + o$usual + 60)); if (start >= to) return(NULL)
  times <- seq(start, to - 1, by = 1)
  f <- e7s_features(x, times, o); late <- e7s_features(x, times, o, o$late)
  names(late) <- paste0(names(late), "_late")
  bind_cols(f, e7s_targets(x, times, f$base, o), late[, -1])
}

# Builds or reuses one file per day (UTC) in `cache`. The last, unfinished day is always rebuilt.
build_e7s <- function(dir, cache, o = e7s_settings) {
  ix <- open_dataset(file.path(dir, "kalshi_index_5hz")) |> summarise(lo = min(recv_ns), hi = max(recv_ns)) |> collect()
  lo <- as.numeric(ix$lo %/% 1000L) / 1e6; hi <- as.numeric(ix$hi %/% 1000L) / 1e6 - max(o$horizons) - 60
  dir.create(cache, recursive = TRUE, showWarnings = FALSE)
  days <- seq(floor(lo / o$block) * o$block, hi, by = o$block)
  bind_rows(lapply(days, function(d) {
    file <- file.path(cache, sprintf("%s_%s.parquet", o$version, format(as.POSIXct(d, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d")))
    whole <- d + o$block <= hi
    if (whole && file.exists(file)) return(read_parquet(file))
    b <- build_block(dir, max(d, lo), min(d + o$block, hi), o); if (is.null(b)) return(NULL)
    if (whole) write_parquet(b, file)
    b
  }))
}

# Walk-forward predictions of `y` from `cols`: each block is predicted from the blocks before it. Inputs are
# standardized on the training data, and there is no intercept, so with no information the prediction is no change.
# Every test row gets a prediction, even where its own target is missing; only training needs the target.
walk_e7s <- function(d, cols, y, test, o = e7s_settings) {
  blk <- floor(d$time / o$block); pred <- rep(NA_real_, nrow(d))
  for (b in sort(unique(blk[test]))) {
    tr <- which(blk < b & is.finite(y)); tr <- tr[seq(1, length(tr), by = o$fit_every)]; te <- which(blk == b & test)
    if (length(tr) < 1000) next
    X <- as.matrix(d[tr, cols]); mu <- colMeans(X); s <- apply(X, 2, sd); s[!is.finite(s) | s == 0] <- 1
    Z <- sweep(sweep(X, 2, mu), 2, s, "/")
    beta <- if (length(cols) == 1) sum(Z * y[tr]) / sum(Z^2) else {
      # The penalty is the one that predicts best in time-ordered folds inside the training data.
      folds <- ceiling(5 * seq_along(tr) / length(tr))
      as.numeric(coef(cv.glmnet(Z, y[tr], alpha = 0, intercept = FALSE, standardize = FALSE, foldid = folds), s = "lambda.min"))[-1]
    }
    pred[te] <- drop(sweep(sweep(as.matrix(d[te, cols]), 2, mu), 2, s, "/") %*% beta)
  }
  pred
}

# Out-of-sample R^2 against predicting no change (or, with `ref`, the gain over another model's predictions),
# with a 95% interval from resampling whole hours.
score_r2 <- function(y, p, time, ref = 0, o = e7s_settings) {
  h <- floor(time / o$boot); a <- tapply((y - ref)^2 - (y - p)^2, h, sum); s <- tapply(y^2, h, sum)
  set.seed(1); b <- replicate(o$draws, { i <- sample.int(length(a), replace = TRUE); sum(a[i]) / sum(s[i]) })
  c(r2 = sum(a) / sum(s), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}

# ---- The settlement-score part of the pass rule (plan Section 13, E7-S step 4) ----

# Settlement averages from the recorded index: the prints stamped T-60 to T-1, the window all 39 settlements checked
# on Dec 27, 2026 matched to the cent. The 5 Hz values at whole seconds are the one-second channel's.
settlements <- function(ix) {
  s <- ix$path[ix$path$src == round(ix$path$src), ]; if (!nrow(s)) return(tibble(close = numeric(), settle = numeric()))
  closes <- seq(ceiling(min(s$src) / 3600) * 3600, floor(max(s$src) / 3600) * 3600, by = 3600)
  a <- vapply(closes, function(T) { v <- s$value[s$src >= T - 60 & s$src <= T - 1]; if (length(v) == 60) mean(v) else NA_real_ }, 0)
  tibble(close = closes, settle = a) |> filter(!is.na(settle))
}

# The window prints of the event closing at `close` that had been received by time u: how many, and their sum.
window_seen <- function(known, close, u) {
  k <- known[known$t <= u & known$src >= close - 60 & known$src <= close - 1 & known$src == round(known$src), ]
  v <- k$value[!duplicated(k$src)]; c(n = length(v), sum = sum(v))
}

# The drift of the settlement average from the short-horizon forecasts, in dollars (plan Section 6.3):
# (1/60) times the forecast change of each print not yet published, using the forecast for min(seconds ahead, 60).
#   left: seconds to the close. d: forecasts in bp for o$horizons, made against the index value `base`.
drift_dollars <- function(base, left, d, o = e7s_settings) {
  if (any(is.na(d))) return(0)                                    # no forecast: no drift (the registered fallback)
  h <- left - seq_len(min(60, max(left - 1, 0)))                  # prints stamped T-1, T-2, ... still to come
  if (!length(h)) return(0)
  base * sum(approx(c(0, o$horizons), c(0, d), xout = pmin(h, 60), rule = 2)$y) / 1e4 / 60
}

# Log density of a unit-variance Student-t.
log_shape <- function(z, nu) { k <- sqrt(nu / (nu - 2)); dt(z * k, nu, log = TRUE) + log(k) }

# At every checkpoint of every recorded hour, the settlement is priced as Layer 1 does with zero drift, then with
# the drift added. Returns the gain in log score from adding it, for each hour, checkpoint, and model.
#   ix: load_index() output covering the hours, with at least an hour before them for the width.
#   pred: time, model, and forecasts d_1 ... d_60 in bp made at that time. A model with no row at a time has no drift.
settle_e7s <- function(ix, pred, o = e7s_settings) {
  s <- settlements(ix); known <- ix$known
  win <- known[known$src == round(known$src) & known$src %% 3600 >= 3540, ]   # only window prints are needed
  m <- seq(ceiling(min(ix$path$src) / 60) * 60, max(ix$path$src), by = 60)
  var <- ewma_variance(m, ix$path$value[pmax(findInterval(m, ix$path$src), 1)], o$width_half_life)
  cp <- unlist(o$checkpoints, use.names = FALSE); label <- rep(names(o$checkpoints), lengths(o$checkpoints))
  dcols <- paste0("d_", o$horizons); models <- unique(pred$model); out <- list()
  for (i in seq_len(nrow(s))) for (j in seq_along(cp)) {
    close <- s$close[i]; left <- cp[j]; t <- close - left; u <- t - o$delay
    b <- findInterval(u, known$t); if (b == 0 || u - known$t[b] > o$index_stale) next   # the index the model would have
    base <- known$value[b]; v <- var[findInterval(t - 1, m)]
    if (!length(v) || !is.finite(v)) next
    seen <- window_seen(win, close, u)
    f <- settlement_dist(base, left, v, seen[["sum"]], as.integer(seen[["n"]]), 0, 60L, 1L)
    z0 <- (s$settle[i] - f$mean) / f$sd; at <- pred[pred$time == t, ]
    gain <- vapply(models, function(mo) {
      a <- at[at$model == mo, ]; dz <- if (nrow(a)) drift_dollars(base, left, unlist(a[1, dcols]), o) / f$sd else 0
      log_shape(z0 - dz, o$nu) - log_shape(z0, o$nu) }, 0)
    out[[length(out) + 1]] <- tibble(close, checkpoint = label[j], left, model = models, gain, z = z0)
  }
  bind_rows(out)
}

# Mean gain per hour at each checkpoint (in-window times averaged within the hour first), with a 95% interval
# from resampling hours.
score_settle <- function(r, o = e7s_settings) {
  boot <- function(g) { set.seed(1); b <- replicate(o$draws, mean(sample(g, replace = TRUE))); tibble(est = mean(g), low = quantile(b, .025), high = quantile(b, .975)) }
  per_hour <- r |> group_by(model, checkpoint, close) |> summarise(gain = mean(gain), .groups = "drop")
  per_hour |> group_by(model, checkpoint) |> reframe(hours = n(), boot(gain))
}

# The registered rule for the settlement part: a gain above 0 at 1 minute and in the window, where the forecast
# matters most, and no clear loss at 5 minutes, where the drift is the 60-second forecast alone.
settle_passes <- function(sc) {
  g <- function(k, f) { x <- sc[sc$checkpoint == k, ]; nrow(x) == 1 && f(x) }
  g("1 minute", function(x) x$est > 0) && g("in the window", function(x) x$est > 0) && g("5 minutes", function(x) x$high >= 0)
}
