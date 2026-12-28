# Rscript research/shape/tests/test_shape.R
suppressMessages(library(testthat)); source("research/model/functions.R"); source("research/shape/functions.R")

# Draws from the standardized skewed t: negative with probability 1 / (1 + g^2), as -|T| / g, otherwise |T| g.
rskew <- function(n, nu, g) {
  t <- abs(rt(n, nu)); x <- ifelse(runif(n) < 1 / (1 + g^2), -t / g, t * g); k <- skew_moments(nu, g)
  (x - k$mean) / k$sd
}
# Made-up hours: four horizons, a constant width, settlements drawn with skew g (one value per month).
fake_hours <- function(months, g, per_month = 400, nu = 5, seed = 1) {
  set.seed(seed)
  bind_rows(lapply(seq_len(months), function(m) {
    first <- as.numeric(as.POSIXct(sprintf("2025-%02d-01", m), tz = "UTC"))
    close <- first + round(seq(3600, 27 * 86400, length.out = per_month))    # spread over the month, whatever the count
    bind_rows(lapply(c(5, 15, 30, 60), function(h) {
      var <- 1e-6 * h; z <- rskew(per_month, nu, g[m])
      tibble(close, left = h, spot = 50000, var, scale = 1, nu = nu, settle = 50000 * exp(z * sqrt(var)))
    }))
  }))
}

test_that("the skewed shape has total 1, mean 0 and variance 1, and is the current shape when g = 1", {
  for (g in c(.8, .9, 1, 1.15, 1.25)) for (nu in c(3.5, 5, 30)) {
    f <- function(z) dskew(z, nu, g); k <- skew_moments(nu, g); kink <- -k$mean / k$sd   # where the two halves meet
    I <- function(h, to = Inf) integrate(h, -Inf, min(kink, to), rel.tol = 1e-12)$value + if (to > kink) integrate(h, kink, to, rel.tol = 1e-12)$value else 0
    expect_equal(I(f), 1, tolerance = 1e-9)
    expect_equal(I(function(z) z * f(z)), 0, tolerance = 1e-9)
    expect_equal(I(function(z) z^2 * f(z)), 1, tolerance = 1e-9)
    for (q in c(-2, -.3, 0, .4, 2.5)) expect_equal(pskew(q, nu, g), I(f, q), tolerance = 1e-9)
  }
  s <- c(49900, 50000, 50150); v <- c(4e-6, 9e-6, 1e-5)
  expect_equal(skew_log_score(s, 50000, v, 5, 1), log_score(s, 50000, v, 5))
  expect_equal(skew_log_score(s, 50000, v, c(4, 5, 6), 1), log_score(s, 50000, v, c(4, 5, 6)))
  expect_gt(pskew(2, 5, .85), pskew(2, 5, 1))          # g below 1 leaves less beyond +2 widths ...
  expect_gt(pskew(-2, 5, .85), pskew(-2, 5, 1))        # ... and more below -2
})

test_that("the fit finds a planted skew, and stays at its bound when the skew is outside it", {
  d <- fake_hours(1, .9, per_month = 20000)
  g <- fit_skew(d); expect_named(g, c("5", "15", "30", "60")); expect_true(all(abs(g - .9) < .03))
  expect_true(all(abs(fit_skew(fake_hours(1, 1, per_month = 20000)) - 1) < .03))
  expect_true(all(fit_skew(fake_hours(1, .6, per_month = 5000)) < .81))
})

test_that("each month is fitted on earlier months only, and the first months are not scored", {
  o <- modifyList(skew_settings, list(train_months = 3))
  d <- walk_skew(fake_hours(5, c(1, 1, 1, .8, .8), per_month = 3000), o)
  month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
  expect_equal(sort(unique(month)), c("2025-04", "2025-05"))
  expect_true(all(abs(d$g[month == "2025-04"] - 1) < .04))                 # only the symmetric months were seen
  expect_true(all(d$g[month == "2025-05"] < max(d$g[month == "2025-04"])))  # April's skew now counts
})

test_that("the pass rule needs the pooled interval above 0 and every horizon above 0", {
  h <- function(m) cbind(mean = m, low = m - 1, high = m + 1)
  expect_true(skew_verdict(list(all = c(mean = .002, low = .001, high = .003), by_horizon = h(c(.001, .002, .003, .001)))))
  expect_false(skew_verdict(list(all = c(mean = .002, low = -.001, high = .003), by_horizon = h(c(.001, .002, .003, .001)))))
  expect_false(skew_verdict(list(all = c(mean = .002, low = .001, high = .003), by_horizon = h(c(.001, -.0001, .003, .001)))))
  d <- walk_skew(fake_hours(4, c(.85, .85, .85, .85), per_month = 3000), modifyList(skew_settings, list(train_months = 2)))
  g <- skew_gain(d); expect_true(skew_verdict(g)); expect_equal(g$hours, nrow(d))
  d1 <- walk_skew(fake_hours(4, c(1, 1, 1, 1), per_month = 3000, seed = 2), modifyList(skew_settings, list(train_months = 2)))
  expect_false(skew_verdict(skew_gain(d1)))
})

test_that("the tail table compares what happened with both shapes", {
  d <- fake_hours(1, .85, per_month = 20000); d$g <- .85
  t <- tail_table(d)
  expect_equal(t$widths, c(1, 1.5, 2))
  expect_true(all(abs(t$up_skewed - t$up_seen) < abs(t$up_symmetric - t$up_seen)))
  expect_true(all(t$up_seen < t$down_seen))
  d$g <- 1; t1 <- tail_table(d); expect_equal(t1$up_symmetric, t1$up_skewed)
})
