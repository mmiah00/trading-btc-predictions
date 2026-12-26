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
  r2 <- c(NA, diff(log(m$price)))^2
  vol <- m$cb_volume + m$bs_volume; vol[is.na(m$price)] <- NA
  slot <- season_slot(m$start); day <- m$start %/% 86400
  raw <- cums(r2)
  d$actual <- remaining(raw, d)
  weights <- d$left - 1 + 1 / 3
  hl <- 30; keep <- 2^(-1 / hl)
  filled <- ifelse(is.na(r2), 0, r2); seen <- as.numeric(!is.na(r2))
  ew <- stats::filter(filled, keep, "recursive") / stats::filter(seen, keep, "recursive")
  d$ewma <- pmax(as.numeric(ew)[d$now], o$floor_rv) * weights
  lagged <- function(cs, floor) sapply(o$lags, function(n) log(pmax(window_sum(cs, d$now, n) / n, floor)))
  x_raw <- lagged(raw, o$floor_rv)
  y_raw <- log(pmax(d$actual / weights, o$floor_rv))
  for (v in c("har", "har_season", "har_volume", "volume_clock")) d[[v]] <- NA_real_

  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
  for (mo in unique(month)[-seq_len(o$train_months)]) {
    from <- as.numeric(as.POSIXct(paste0(mo, "-01"), tz = "UTC"))
    past <- which(m$start < from & m$start >= from - o$season_days * 86400)
    s_var <- fit_season(r2[past], slot[past], day[past])[slot]
    s_vol <- fit_season(vol[past], slot[past], day[past])[slot]
    c_var <- cums(r2 / s_var); c_vol <- cums(vol / s_vol)
    c_sv <- cums(s_var); c_sw <- cums(s_vol)
    w_var <- remaining(c_sv, d); w_vol <- remaining(c_sw, d)   # known ahead: only the calendar
    x_var <- lagged(c_var, o$floor_rv); x_vol <- lagged(c_vol, o$floor_vol)
    y_var <- log(pmax(d$actual / w_var, o$floor_rv)); y_vol <- log(pmax(remaining(cums(vol), d) / w_vol, o$floor_vol))
    for (h in o$left) {
      tr <- which(d$left == h & d$close <= from); te <- which(d$left == h & month == mo)
      # Forecasts of logs are turned back into variances with the average training error (smearing).
      run <- function(x, y, scale) {
        b <- least_squares(x[tr, , drop = FALSE], y[tr])
        e <- y[tr] - predict_ls(b, x[tr, , drop = FALSE])
        exp(predict_ls(b, x[te, , drop = FALSE])) * mean(exp(e), na.rm = TRUE) * scale[te]
      }
      d$har[te] <- run(x_raw, y_raw, weights)
      d$har_season[te] <- run(x_var, y_var, w_var)
      b <- least_squares(x_vol[tr, ], y_vol[tr]); v_hat <- predict_ls(b, x_vol)   # forecast log volume
      d$har_volume[te] <- run(cbind(x_var, v_hat), y_var, w_var)
      # Variance per BTC traded, with the calendar entering only through volume.
      x_k <- lagged(raw, o$floor_rv) - lagged(cums(vol), o$floor_vol)
      clock <- exp(v_hat) * w_vol
      d$volume_clock[te] <- run(x_k, log(pmax(d$actual, o$floor_rv)) - log(clock), clock)
    }
  }
  d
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
