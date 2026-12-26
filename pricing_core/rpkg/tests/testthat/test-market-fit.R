K <- seq(48000, 52000, 100) - 0.01

# Quotes on whole cents around a true probability, as Kalshi shows them.
quotes <- function(p, half = 0.005) {
  bid <- pmax(floor((p - half) * 100 + 0.5) / 100, 0)
  ask <- pmin(pmax(ceiling((p + half) * 100 - 0.5) / 100, bid + 0.01), 1)
  data.frame(bid = ifelse(bid <= 0, NA, bid), ask = ifelse(ask >= 1, NA, ask))
}
truth <- function(m, s, nu = Inf) shape_cdf((m - K) / s, nu)

# The same cost written independently in R, to check that the C++ search finds its minimum.
cost_r <- function(m, s, nu, k, bid, ask, pull = 0.02, h = 0.02) {
  p <- if (is.infinite(nu)) pnorm((m - k) / s) else pt((m - k) / s * sqrt(nu / (nu - 2)), nu)
  b <- ifelse(is.na(bid), 0, bid); a <- ifelse(is.na(ask), 1, ask)
  use <- !(is.na(bid) & is.na(ask))
  d <- pmax(b - p, p - a, 0); w <- 1 / pmax(a - b, 0.01)
  two <- !is.na(bid) & !is.na(ask)
  sum((w * (ifelse(d <= h, d^2, h * (2 * d - h)) + ifelse(two, pull * (p - (a + b) / 2)^2, 0)))[use])
}

test_that("recovers a known center and width from whole-cent quotes", {
  for (m in c(49712.3, 50000, 50260)) for (s in c(120, 300, 700)) {
    q <- quotes(truth(m, s))
    f <- fit_ladder(K, q$bid, q$ask)
    expect_true(f$ok && !f$crossed)
    expect_lt(abs(f$mean - m), 0.02 * s)
    expect_lt(abs(f$sd / s - 1), 0.02)
    expect_lt(f$max_miss, 0.005)
  }
})

test_that("recovers fat tails, and calls a normal ladder normal", {
  k4 <- quotes(truth(50050, 400, 4), 0.001)
  f <- fit_ladder(K, k4$bid, k4$ask, nu = "fit")
  expect_true(f$nu > 3.2 && f$nu < 5.5)
  expect_equal(f$sd, 400, tolerance = 0.08)
  n <- quotes(truth(50050, 400), 0.001)
  expect_gt(fit_ladder(K, n$bid, n$ask, nu = "fit")$nu, 15)
})

test_that("finds the minimum of the stated cost", {
  set.seed(3)
  for (i in 1:12) {
    nu <- if (i %% 2) Inf else 5
    q <- quotes(pmin(pmax(truth(runif(1, 49700, 50300), runif(1, 150, 600), nu) + rnorm(length(K), 0, 0.01), 0), 1), runif(1, 0.005, 0.03))
    f <- fit_ladder(K, q$bid, q$ask, nu = nu)
    best <- min(vapply(c(0.7, 1, 1.4), function(z) optim(c(f$mean, log(f$sd * z)), function(x) cost_r(x[1], exp(x[2]), nu, K, q$bid, q$ask),
                       control = list(reltol = 1e-14, maxit = 2000, parscale = c(100, 1)))$value, 0))
    expect_equal(f$cost, cost_r(f$mean, f$sd, nu, K, q$bid, q$ask), tolerance = 1e-6)
    expect_lt(f$cost, best * (1 + 1e-4) + 1e-12)
  }
})

test_that("one stale quote barely moves the fit", {
  q <- quotes(truth(50000, 300))
  i <- which.min(abs(K - 50200))
  bad <- q
  bad$bid[i] <- 0.60; bad$ask[i] <- 0.61                       # should be about 0.25
  f <- fit_ladder(K, bad$bid, bad$ask)
  expect_true(f$crossed)
  expect_lt(abs(f$mean - 50000), 0.15 * 300)
  expect_equal(f$max_miss, 0.35, tolerance = 0.15)
})

test_that("crossed ladders are flagged, inverted mids alone are not", {
  expect_false(fit_ladder(c(1, 2, 3), c(0.6, 0.3, 0.1), c(0.7, 0.62, 0.2))$crossed)
  expect_false(fit_ladder(c(1, 2, 3), c(0.40, 0.45, 0.1), c(0.60, 0.59, 0.2))$crossed)  # mids inverted
  expect_true(fit_ladder(c(1, 2, 3), c(0.40, 0.65, 0.1), c(0.60, 0.70, 0.2))$crossed)
})

test_that("too little information gives ok = FALSE, unless the width is known", {
  bid <- c(0.98, 0.45, NA); ask <- c(NA, 0.47, 0.01)
  expect_false(fit_ladder(c(49900, 50000, 50100), bid, ask)$ok)
  f <- fit_ladder(c(49900, 50000, 50100), bid, ask, sd = 30)
  expect_true(f$ok)
  expect_equal(f$sd, 30)
  expect_equal(f$mean, 50000 + 30 * qnorm(0.46), tolerance = 1e-5)
  expect_false(fit_ladder(K, rep(NA, length(K)), rep(NA, length(K)))$ok)
})

test_that("order does not matter, and many ladders match one at a time", {
  a <- quotes(truth(49900, 250)); b <- quotes(truth(50200, 500))
  one <- fit_ladder(K, a$bid, a$ask)
  o <- sample(length(K))
  expect_equal(fit_ladder(K[o], a$bid[o], a$ask[o])$mean, one$mean, tolerance = 1e-8)
  both <- fit_ladders(rep(c(7, 9), each = length(K)), c(K, K), c(a$bid, b$bid), c(a$ask, b$ask))
  expect_equal(both$id, c(7, 9))
  expect_equal(both$mean[1], one$mean)
  expect_equal(both$sd[2], fit_ladder(K, b$bid, b$ask)$sd)
  expect_error(fit_ladders(c(1, 2, 1), 1:3, rep(0.4, 3), rep(0.5, 3)), "together")
})

test_that("implied volatility inverts the pricing formula", {
  v <- vol_to_var(0.63)
  for (off in 0:1) for (tau in c(3600, 600, 61, 45.5, 12)) {
    n <- 60 - pmin(60, pmax(0, ceiling(tau) - off))
    d <- settlement_dist(50000, tau, v, sum_obs = n * 50000, n_obs = n, last_print_offset = off)
    expect_equal(implied_variance(d$sd, 50000, tau, last_print_offset = off), v)
  }
  expect_true(is.na(implied_variance(10, 50000, 0)))
})

test_that("bad inputs stop", {
  expect_error(fit_ladder(1:3, c(0.5, 1.2, 0.1), c(0.6, 0.7, 0.2)), "between 0 and 1")
  expect_error(fit_ladder(1:3, c(0.5, 0.2), c(0.6, 0.7, 0.2)), "length")
})
