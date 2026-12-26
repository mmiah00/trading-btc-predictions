# Distribution of the settlement average. Every input is a single value or one per row.
#   spot         best estimate of the index now
#   tau          seconds to the close
#   var_per_sec  variance of one-second log returns: a number, one per row, or a matrix whose
#                columns are minutes before the close (column 1 = final minute)
#   sum_obs, n_obs  window prints received so far
#   rel_err2     relative variance of our index source against the true index
settlement_dist <- function(spot, tau, var_per_sec, sum_obs = 0, n_obs = 0, rel_err2 = 0,
                            prints = 60L, last_print_offset = 1L) {
  if (!is.matrix(var_per_sec)) var_per_sec <- matrix(as.numeric(var_per_sec), ncol = 1)
  settlement_dist_cpp(spot, tau, var_per_sec, sum_obs, n_obs, rel_err2, prints, last_print_offset)
}

# P(settlement > strike). nu = Inf is the normal shape; lower values have fatter tails.
prob_above <- function(dist, strike, nu = Inf) prob_above_cpp(dist$mean, dist$sd, strike, nu)

# Prices every strike of one event at one moment.
price_ladder <- function(spot, tau, var_per_sec, strikes, nu = Inf, ...) {
  if (!is.matrix(var_per_sec)) var_per_sec <- matrix(as.numeric(var_per_sec), nrow = 1)
  d <- settlement_dist(spot, tau, var_per_sec, ...)
  if (nrow(d) != 1) stop("price_ladder prices one moment; use settlement_dist and prob_above for many")
  data.frame(strike = strikes, z = (d$mean - strikes) / d$sd, p = prob_above(d, strikes, nu))
}

shape_cdf <- function(z, nu = Inf) shape_cdf_cpp(as.numeric(z), nu)

# Variance per second after each price, using only prices up to that point. NA until warmed up.
# `time` is in seconds; sample about once a minute.
ewma_variance <- function(time, price, half_life = 1800, max_gap = 90, min_weight = 0.5)
  ewma_variance_cpp(as.numeric(time), as.numeric(price), half_life, max_gap, min_weight)

annual_vol <- function(var_per_sec) sqrt(var_per_sec * 365 * 86400)
vol_to_var <- function(annual_vol) annual_vol^2 / (365 * 86400)
