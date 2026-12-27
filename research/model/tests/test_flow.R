# Rscript research/model/tests/test_flow.R     (no internet needed)
library(testthat); source("research/model/flow_functions.R")
set.seed(1); n <- 2e5; tr <- data.frame(id = 1e6 + cumsum(sample(1:2, n, TRUE)), t = cumsum(rexp(n) * rep(exp(rnorm(200, -1, 1.5)), each = 1000)))   # busy and quiet spells, missing numbers
tr$buy <- runif(n) < .5; tr$size <- rexp(n); tr$price <- 1
get <- function(after) lapply(after, function(a) { i <- findInterval(a - 1, tr$id); tr[max(1, i - 999):i, ] })
test_that("the search returns exactly the trades in the window", {
  map <- tr[c(1000, 60000, 120000, n), c("id", "t")]; targets <- runif(60, map$t[1] + 400, map$t[4] - 10)
  got <- trades_before(targets, 300, map, get)
  for (i in seq_along(targets)) expect_equal(got[[i]]$id, tr$id[tr$t >= targets[i] - 300 & tr$t < targets[i]])
})
test_that("the taker's side is read correctly", {
  p <- parse_trades('[{"trade_id":5,"side":"sell","size":"2","price":"10","time":"2026-01-01T00:00:01.5Z"}]'); expect_true(p$buy); expect_equal(p$t %% 60, 1.5)
})
test_that("minutes and inputs add up", {
  p <- data.frame(id = 1:4, t = c(700, 939, 950, 999.9), buy = c(TRUE, FALSE, TRUE, TRUE), size = c(3, 1, .5, 2)); f <- flow_minutes(p, 1000, 5)
  expect_equal(f$bought, c(2.5, 0, 0, 0, 3)); expect_equal(f$sold, c(0, 1, 0, 0, 0)); expect_equal(f$big_bought, c(2, 0, 0, 0, 3))
  x <- flow_inputs(cbind(close = 7, f), c("7" = 10)); expect_equal(unlist(x[1, -1], use.names = FALSE), c(1, 4.5 / 6.5, .45, .4))
})
cat("ok\n")
