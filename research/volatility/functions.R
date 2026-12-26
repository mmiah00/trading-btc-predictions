# Volatility forecasts for the time left before an hourly settlement (docs/COMPLETE-PLAN.md, Section 6.4).
# Everything a forecast uses is known at the moment it is made; fitted parts use only earlier months.
suppressMessages(library(dplyr))
vol_settings <- list(left = c(60, 30, 15, 5), lags = c(5, 15, 60, 1440, 10080), season_days = 365, nu = 5,
                     floor_rv = 1e-10, floor_vol = 1e-3, train_months = 12)

# Position in the New York week, as one of 3 x 288 five-minute slots (weekday, Saturday, Sunday).
# New York time, because US data releases and market hours follow it through clock changes.
season_slot <- function(start) {
  p <- as.POSIXlt(as.POSIXct(start, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")
  kind <- ifelse(p$wday == 6, 1L, ifelse(p$wday == 0, 2L, 0L))
  kind * 288L + (p$hour * 60L + p$min) %/% 5L + 1L
}

# Average size of x in each slot relative to its day, smoothed over neighbors, averaging 1 over the week.
fit_season <- function(x, slot, day) {
  ok <- !is.na(x); x <- x[ok]; slot <- slot[ok]; day <- day[ok]
  level <- ave(x, day); use <- level > 0
  rel <- pmin(x[use] / level[use], 100)                      # one crash must not define a time of day
  sums <- tapply(rel, factor(slot[use], levels = 1:864), sum); n <- tapply(rel, factor(slot[use], levels = 1:864), length)
  sums[is.na(sums)] <- 0; n[is.na(n)] <- 0
  out <- numeric(864)
  for (k in 0:2) {
    i <- k * 288 + 1:288; w <- if (k == 0) 1 else 6          # weekends have less data, so smooth more
    around <- function(v) rowSums(sapply(-w:w, function(d) v[i][(seq_len(288) - 1 + d) %% 288 + 1]))
    out[i] <- around(sums) / pmax(around(n), 1)
  }
  out[out <= 0] <- 1
  out / weighted.mean(out, rep(c(5, 1, 1), each = 288))
}

# Sum of x over the `n` rows ending at each position in `at`; NA if over 10% is missing, else scaled up.
window_sum <- function(cs, at, n) {
  a <- at - n
  bad <- a < 0; a[bad] <- 0
  got <- cs$n[at + 1] - cs$n[a + 1]
  out <- (cs$s[at + 1] - cs$s[a + 1]) * n / got
  out[bad | got < 0.9 * n] <- NA
  out
}
cums <- function(x) list(s = c(0, cumsum(ifelse(is.na(x), 0, x))), n = c(0, cumsum(!is.na(x))))

# One row per hourly close and minutes left. `now` is the last minute known when forecasting.
checkpoints <- function(m, hours, o = vol_settings) {
  i <- match(hours$close - 60, m$start)
  d <- merge(data.frame(close = hours$close, settle = hours$estimate, official = hours$value, end = i), data.frame(left = o$left))
  d$now <- d$end - d$left
  d <- d[!is.na(d$end) & d$now > 0, ]
  d$spot <- m$price[d$now]
  d[order(d$close, -d$left), ]
}

# The settlement averages the final minute, so that minute's variance counts for one third.
remaining <- function(cs, d) {
  before <- numeric(nrow(d)); for (h in unique(d$left)) { k <- d$left == h; before[k] <- window_sum(cs, d$end[k] - 1, h - 1) }
  before + window_sum(cs, d$end, 1) / 3
}

least_squares <- function(x, y) { ok <- complete.cases(x, y) & is.finite(y); .lm.fit(cbind(1, x[ok, , drop = FALSE]), y[ok])$coefficients }
predict_ls <- function(b, x) drop(cbind(1, x) %*% b)

# Forecasts for every checkpoint from the first test month on, refitted at the start of each month.
#   ewma            30-minute half-life average, the simple benchmark
#   har             regression on variance over the past 5 min, 15 min, hour, day, and week
#   har_season      the same after removing the usual pattern by time of day (the "calendar clock")
#   har_volume      har_season plus forecast trading volume (E5, nested test)
#   volume_clock    forecast volume times forecast variance per BTC traded (E5, full version)
forecast_all <- function(m, d, o = vol_settings) {
  b <- vol_basics(m, d, o); d <- b$d
  for (v in c("har", "har_season", "har_volume", "volume_clock")) d[[v]] <- NA_real_
  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
  for (mo in unique(month)[-seq_len(o$train_months)]) {
    from <- as.numeric(as.POSIXct(paste0(mo, "-01"), tz = "UTC"))
    season <- vol_season(b, from, o); x <- vol_features(b, season, o)
    fit <- vol_fit(x, d, which(d$close <= from), o); te <- which(month == mo)
    p <- vol_apply(fit, x, d, te)
    for (v in names(p)) d[[v]][te] <- p[[v]]
  }
  d
}

# The pieces of forecast_all, also used to forecast live with saved coefficients.
vol_basics <- function(m, d, o = vol_settings) {
  r2 <- c(NA, diff(log(m$price)))^2
  vol <- m$cb_volume + m$bs_volume; vol[is.na(m$price)] <- NA
  d$actual <- remaining(cums(r2), d)
  d$weights <- d$left - 1 + 1 / 3
  keep <- 2^(-1 / 30); filled <- ifelse(is.na(r2), 0, r2); seen <- as.numeric(!is.na(r2))
  ew <- stats::filter(filled, keep, "recursive") / stats::filter(seen, keep, "recursive")
  d$ewma <- pmax(as.numeric(ew)[d$now], o$floor_rv) * d$weights
  list(d = d, r2 = r2, vol = vol, start = m$start, slot = season_slot(m$start), day = m$start %/% 86400)
}
vol_season <- function(b, from, o = vol_settings) {
  past <- which(b$start < from & b$start >= from - o$season_days * 86400)
  list(var = fit_season(b$r2[past], b$slot[past], b$day[past]), vol = fit_season(b$vol[past], b$slot[past], b$day[past]))
}
# Inputs and targets for each checkpoint. The w_ terms are known ahead, since they come only from the calendar.
vol_features <- function(b, season, o = vol_settings) {
  d <- b$d; s_var <- season$var[b$slot]; s_vol <- season$vol[b$slot]
  lagged <- function(x, floor) { cs <- cums(x); matrix(sapply(o$lags, function(n) log(pmax(window_sum(cs, d$now, n) / n, floor))), nrow(d)) }
  w_var <- remaining(cums(s_var), d); w_vol <- remaining(cums(s_vol), d)
  raw <- lagged(b$r2, o$floor_rv)
  list(raw = raw, var = lagged(b$r2 / s_var, o$floor_rv), vol = lagged(b$vol / s_vol, o$floor_vol), per_btc = raw - lagged(b$vol, o$floor_vol),
       w_var = w_var, w_vol = w_vol, y_raw = log(pmax(d$actual / d$weights, o$floor_rv)), y_var = log(pmax(d$actual / w_var, o$floor_rv)),
       y_vol = log(pmax(remaining(cums(b$vol), d) / w_vol, o$floor_vol)), y_act = log(pmax(d$actual, o$floor_rv)))
}
vol_fit <- function(x, d, train, o = vol_settings) {
  # Forecasts of logs are turned back into variances with the average training error (smearing).
  one <- function(X, y, tr) { b <- least_squares(X[tr, , drop = FALSE], y[tr]); list(b = b, smear = mean(exp(y[tr] - predict_ls(b, X[tr, , drop = FALSE])), na.rm = TRUE)) }
  setNames(lapply(o$left, function(h) {
    tr <- train[d$left[train] == h]
    b <- least_squares(x$vol[tr, ], x$y_vol[tr]); v_hat <- predict_ls(b, x$vol)
    list(vol = b, har = one(x$raw, x$y_raw, tr), har_season = one(x$var, x$y_var, tr), har_volume = one(cbind(x$var, v_hat), x$y_var, tr),
         volume_clock = one(x$per_btc, x$y_act - v_hat - log(x$w_vol), tr))
  }), o$left)
}
vol_apply <- function(fit, x, d, rows) {
  out <- list(har = NA_real_, har_season = NA_real_, har_volume = NA_real_, volume_clock = NA_real_); out <- lapply(out, rep, length(rows))
  for (h in names(fit)) {
    k <- which(d$left[rows] == as.numeric(h)); i <- rows[k]; f <- fit[[h]]; if (!length(i)) next
    v_hat <- predict_ls(f$vol, x$vol[i, , drop = FALSE])
    run <- function(g, X, scale) exp(predict_ls(g$b, X)) * g$smear * scale
    out$har[k] <- run(f$har, x$raw[i, , drop = FALSE], d$weights[i]); out$har_season[k] <- run(f$har_season, x$var[i, , drop = FALSE], x$w_var[i])
    out$har_volume[k] <- run(f$har_volume, cbind(x$var[i, , drop = FALSE], v_hat), x$w_var[i])
    out$volume_clock[k] <- run(f$volume_clock, x$per_btc[i, , drop = FALSE], exp(v_hat) * x$w_vol[i])
  }
  out
}

models <- c("ewma", "har", "har_season", "har_volume", "volume_clock")
qlike <- function(actual, forecast) { r <- actual / forecast; r - log(r) - 1 }        # 0 is perfect, lower is better
log_score <- function(settle, spot, var, nu) {                                        # higher is better
  s <- sqrt(var * (nu - 2) / nu)
  dt(log(settle / spot) / s, nu, log = TRUE) - log(s)
}

# Average and 95% interval, resampling whole weeks because volatility errors cluster.
by_week <- function(x, close, draws = 2000) {
  ok <- is.finite(x); w <- close[ok] %/% (7 * 86400); s <- tapply(x[ok], w, sum); n <- tapply(x[ok], w, length)
  set.seed(1); b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) })
  c(mean = sum(s) / sum(n), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}
