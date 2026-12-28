# Lopsided (skewed) shapes for where BTC settles: registry row sh_skew, plan Section 6.9.
# Needs research/model/functions.R (log_score, fit_calibration, calibration_for, by_week).

skew_settings <- list(
  bounds = c(0.8, 1.25),        # g, the skew: 1 is symmetric, above 1 a longer upper tail, below 1 a longer lower tail
  train_months = 12,            # months before the first scored month, as for the weekend correction
  holdout = "2026-11-01",       # results stop here; November is the confirmation stretch (Decision 72)
  confirm_end = "2026-12-01",
  tails = c(1, 1.5, 2)          # for the report only: settlements beyond this many widths up or down
)

# Fernandez and Steel's skewed Student-t: the right half of a t with nu degrees of freedom is stretched by g and the
# left half shrunk by 1/g (each half keeps the weights that make it integrate to 1), then shifted and scaled back to
# mean 0 and variance 1, so a forecast keeps its center and width. g = 1 gives the symmetric shape now in use.
skew_moments <- function(nu, g) {
  abs_mean <- 2 * sqrt(nu) * gamma((nu + 1) / 2) / (sqrt(pi) * (nu - 1) * gamma(nu / 2))   # E|T|
  m <- abs_mean * (g - 1 / g); second <- nu / (nu - 2) * (g^3 + 1 / g^3) / (g + 1 / g)
  list(mean = m, sd = sqrt(second - m^2))
}
dskew <- function(z, nu, g, log = FALSE) {
  k <- skew_moments(nu, g); x <- k$mean + k$sd * z
  out <- log(2 / (g + 1 / g)) + ifelse(x >= 0, dt(x / g, nu, log = TRUE), dt(x * g, nu, log = TRUE)) + log(k$sd)
  if (log) out else exp(out)
}
pskew <- function(z, nu, g) {                          # P(Z <= z)
  k <- skew_moments(nu, g); x <- k$mean + k$sd * z
  ifelse(x < 0, 2 / (g^2 + 1) * pt(x * g, nu), 1 - 2 * g^2 / (g^2 + 1) * pt(x / g, nu, lower.tail = FALSE))
}
# Settlement log score with the skewed shape; equals log_score() when g = 1.
skew_log_score <- function(settle, spot, var, nu, g) {
  sd <- sqrt(var); dskew(log(settle / spot) / sd, nu, g, log = TRUE) - log(sd)
}

# The skew for each horizon, chosen by settlement log score on top of the current width and tail correction.
#   d: settle, spot, var, scale, nu, left (calibrated forecasts, from research/model/calibrate.R)
fit_skew <- function(d, o = skew_settings) {
  hs <- sort(unique(d$left))
  setNames(vapply(hs, function(h) {
    k <- d$left == h & is.finite(d$var) & is.finite(d$settle)
    optimize(function(g) -mean(skew_log_score(d$settle[k], d$spot[k], d$var[k] * d$scale[k]^2, d$nu[k], g)), o$bounds)$minimum
  }, numeric(1)), hs)
}

# Each month's skew is fitted on earlier months only; the first train_months months are not scored.
walk_skew <- function(d, o = skew_settings) {
  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m"); d$g <- NA_real_
  for (mo in sort(unique(month))[-seq_len(o$train_months)]) {
    te <- month == mo; g <- fit_skew(d[month < mo, ], o)
    d$g[te] <- g[as.character(d$left[te])]
  }
  d[!is.na(d$g), ]
}

# Gain in log score from the skew, above 0 is better: by horizon and pooled, with 95% intervals resampling weeks.
skew_gain <- function(d) {
  gain <- skew_log_score(d$settle, d$spot, d$var * d$scale^2, d$nu, d$g) - log_score(d$settle, d$spot, d$var * d$scale^2, d$nu)
  by_h <- lapply(split(seq_len(nrow(d)), d$left), function(i) by_week(gain[i], d$close[i]))
  list(all = by_week(gain, d$close), by_horizon = do.call(rbind, by_h), hours = nrow(d))
}

# The registered pass rule: the pooled interval is above 0 and the estimate is above 0 at every horizon.
skew_verdict <- function(g) g$all[["low"]] > 0 && all(g$by_horizon[, "mean"] > 0)

# Share of settlements more than `t` widths above (or below) the center, against what the shape says, before and after.
tail_table <- function(d, o = skew_settings) {
  z <- log(d$settle / d$spot) / sqrt(d$var * d$scale^2)
  bind_rows(lapply(o$tails, function(t) tibble(
    widths = t,
    up_seen = mean(z > t), up_symmetric = mean(1 - pskew(t, d$nu, 1)), up_skewed = mean(1 - pskew(t, d$nu, d$g)),
    down_seen = mean(z < -t), down_symmetric = mean(pskew(-t, d$nu, 1)), down_skewed = mean(pskew(-t, d$nu, d$g)))))
}
