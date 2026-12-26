v50 <- vol_to_var(0.5)

# The formula written out second by second, straight from the plan, with none of the shortcuts.
brute_sd <- function(spot, tau, var_of_second, w = 60, off = 1, e2 = 0) {
  u <- 0:(tau - 1)
  n <- pmin(w, pmax(0, u - off + 1))
  spot * sqrt(sum(var_of_second(u) * (n / w)^2) + e2)
}

test_that("matches the plan's formula second by second", {
  for (off in 0:1) for (tau in c(1, 2, 5, 15, 59, 60, 61, 62, 119, 120, 121, 300, 3600)) {
    d <- settlement_dist(50000, tau, v50, last_print_offset = off)
    expect_equal(d$sd, brute_sd(50000, tau, function(u) rep(v50, length(u)), off = off))
    expect_equal(d$mean, 50000)
  }
})

test_that("variance can change minute by minute", {
  curve <- v50 * c(4, 1, 9, 0.5, 2)
  for (off in 0:1) for (tau in c(30, 60, 61, 90, 150, 200, 299, 300, 900)) {
    d <- settlement_dist(50000, tau, matrix(curve, 1), last_print_offset = off, rel_err2 = 1e-9)
    expect_equal(d$sd, brute_sd(50000, tau, function(u) curve[pmin(u %/% 60, 4) + 1], off = off, e2 = 1e-9))
  }
})

test_that("agrees with simulated settlements", {
  set.seed(42)
  n <- 40000
  sim <- function(tau, off, obs) {
    x <- matrix(rnorm(n * tau, sd = sqrt(v50)), n)
    path <- 50000 * exp(t(apply(x, 1, cumsum)))          # columns are prints at T-tau+1 ... T
    if (tau == 1) path <- t(path)
    at <- tau - off - (59:0)                              # window prints as columns; <= 0 is already published
    (rowSums(path[, at[at > 0], drop = FALSE]) + sum(obs)) / 60
  }
  for (off in 0:1) for (tau in c(20, 100)) {
    obs <- if (tau == 20) rep(50010, 60 - (20 - off)) else numeric()
    a <- sim(tau, off, obs)
    d <- settlement_dist(50000, tau, v50, sum_obs = sum(obs), n_obs = length(obs), last_print_offset = off)
    expect_equal(d$prints_left, 60 - length(obs))
    expect_lt(abs(mean(a) - d$mean), 5 * d$sd / sqrt(n))
    expect_equal(sd(a), d$sd, tolerance = 0.02)
    k <- d$mean + c(-1, 0.5) * d$sd
    expect_equal(c(mean(a > k[1]), mean(a > k[2])), prob_above(d, k), tolerance = 0.02)
  }
})

test_that("reproduces the plan's worked numbers", {
  # 15 seconds left at 50% volatility: about $2-3 of uncertainty.
  d <- settlement_dist(50000, 15, v50, sum_obs = 45 * 50000, n_obs = 45, last_print_offset = 0)
  expect_true(d$sd > 2 && d$sd < 3)
  # First 45 seconds averaged $20 above the strike, then BTC drops to $40 below: $5 above.
  d <- settlement_dist(49960, 15, v50, sum_obs = 45 * 50020, n_obs = 45, last_print_offset = 0)
  expect_equal(d$mean, 50005)
  # 30 minutes out, a $1 move is worth about 0.2 cents at the money.
  p <- prob_above(settlement_dist(c(50000, 50001), 1800, v50), 50000)
  expect_equal(diff(p), 0.002, tolerance = 0.1)
  # Well before the window, the average behaves like a price 40 seconds before the last print.
  expect_equal(settlement_dist(50000, 1800, v50, last_print_offset = 0)$sd, 50000 * sqrt(v50 * 1760), tolerance = 0.001)
})

test_that("fractional seconds move smoothly between whole seconds", {
  for (off in 0:1) {
    s <- settlement_dist(50000, seq(0.05, 130, by = 0.05), v50, last_print_offset = off)$sd
    expect_true(all(diff(s) >= 0))
    expect_lt(max(diff(s^2)), 50000^2 * v50 * 0.0501)
  }
})

test_that("a finished window gives exactly 0 or 1", {
  d <- settlement_dist(50000, 0, v50, sum_obs = 60 * 50000.5, n_obs = 60)
  expect_equal(d$sd, 0)
  expect_equal(prob_above(d, c(50000, 50000.5, 50001)), c(1, 0, 0))  # strictly above
})

test_that("late prints are filled in with spot", {
  d <- settlement_dist(50100, 11, v50, sum_obs = 48 * 50000, n_obs = 48)  # 50 published, 48 received
  expect_equal(d$mean, (48 * 50000 + 12 * 50100) / 60)
  expect_equal(d$prints_left, 10)
})

test_that("shapes match R and have unit variance", {
  z <- c(-40, -8, -3, -1, -0.1, 0, 0.1, 1, 3, 8, 40)
  expect_equal(shape_cdf(z), pnorm(z), tolerance = 1e-14)
  for (nu in c(2.1, 3, 4.5, 10, 100, 1e5)) {
    want <- pt(z * sqrt(nu / (nu - 2)), nu)
    got <- shape_cdf(z, nu)
    tiny <- want < 1e-300  # both underflow to zero; a ratio would be 0/0
    expect_lt(max(abs(got[!tiny] / want[!tiny] - 1)), 1e-8)
    expect_true(all(got[tiny] < 1e-300))
  }
  expect_gt(shape_cdf(-3, 4), shape_cdf(-3))
  expect_error(shape_cdf(0, 2), "above 2")
})

test_that("a ladder falls as strikes rise", {
  l <- price_ladder(50000, 1800, v50, seq(40000, 60000, 100), nu = 4)
  expect_true(all(diff(l$p) < 0) && all(l$p > 0 & l$p < 1))
  expect_equal(l$p[l$strike == 50000], 0.5)
})

test_that("bad inputs stop and missing ones stay missing", {
  expect_error(settlement_dist(-1, 60, v50), "spot")
  expect_error(settlement_dist(50000, -1, v50), "tau")
  expect_error(settlement_dist(50000, 60, -v50), "variance")
  expect_error(settlement_dist(50000, 3600, v50, sum_obs = 50000, n_obs = 1), "n_obs")
  expect_error(settlement_dist(50000, 10, v50, sum_obs = 5, n_obs = 0), "sum_obs")
  expect_error(settlement_dist(c(1, 2, 3), c(60, 70), v50), "length")
  d <- settlement_dist(c(50000, NA), 600, v50)
  expect_true(is.na(d$sd[2]) && !is.na(d$sd[1]))
  expect_true(is.na(prob_above(d, 50000)[2]))
})

test_that("EWMA recovers a known volatility and uses only the past", {
  set.seed(1)
  t <- 60 * (0:20000)
  p <- 50000 * exp(cumsum(c(0, rnorm(20000, sd = sqrt(v50 * 60)))))
  v <- ewma_variance(t, p, half_life = 6 * 3600)
  expect_equal(mean(v[5000:20001]), v50, tolerance = 0.05)
  expect_equal(ewma_variance(t[1:500], p[1:500]), ewma_variance(t, p)[1:500])
})

test_that("EWMA weights by half-life, skips gaps, and warms up again", {
  r <- c(0.001, -0.002, 0.003)
  p <- 100 * exp(cumsum(c(0, r)))
  w <- 2^(-c(120, 60, 0) / 60)
  expect_equal(ewma_variance(c(0, 60, 120, 180), p, half_life = 60, min_weight = 0)[4], sum(w * r^2 / 60) / sum(w))
  t <- c(60 * (0:60), 60 * 60 + 7200 + 60 * (0:60))
  x <- c(rep(c(100, 100.1), length.out = 61), rep(c(150, 150.15), length.out = 61))
  v <- ewma_variance(t, x)
  expect_false(is.na(v[61]))
  expect_true(is.na(v[62]))                       # two-hour gap: not ready
  expect_equal(v[122], v[61], tolerance = 0.01)   # the 50% jump across the gap never counts
  expect_error(ewma_variance(c(0, 0), c(1, 1)), "increase")
})
