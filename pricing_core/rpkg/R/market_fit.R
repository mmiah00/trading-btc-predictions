# Fits the distribution implied by one strike ladder. `bid` and `ask` are YES prices in dollars;
# use NA for a missing side. Returns one row; `ok` is FALSE if too few strikes are quoted.
#   nu      tail shape: Inf is normal, or "fit" to estimate it
#   sd      give a width to fit only the center, for moments with few informative strikes
fit_ladder <- function(strike, bid, ask, nu = Inf, sd = NA, ...)
  fit_ladders(rep(1, length(strike)), strike, bid, ask, nu, sd, ...)[, -1]

# The same for many ladders at once. Rows of one ladder must be together and share an id.
fit_ladders <- function(id, strike, bid, ask, nu = Inf, sd = NA, mid_pull = 0.02, huber = 0.02) {
  if (is.unsorted(match(id, unique(id)))) stop("rows with the same id must be together")
  fit <- identical(nu, "fit")
  fit_ladders_cpp(as.numeric(id), strike, bid, ask, as.numeric(sd), if (fit) Inf else nu, fit, mid_pull, huber)
}

# Variance per second at which the model would have width `sd`. Use annual_vol() on the result.
implied_variance <- function(sd, spot, tau, rel_err2 = 0, prints = 60L, last_print_offset = 1L)
  implied_variance_cpp(sd, spot, tau, rel_err2, prints, last_print_offset)
