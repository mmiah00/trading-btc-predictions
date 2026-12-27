# Rscript research/e7s/tests/test_e7s.R     (no internet or recordings needed)
library(testthat); source("research/e7s/functions.R")

# Made-up recordings: a price path every 0.1 s, seven exchanges quoting it every 0.2 s, random trades, and an index
# that prints the price every 0.2 s and arrives `relay` seconds later. With `effect` above 0, the price moves with
# the signed trade flow of the second before.
synth <- function(dir, hours = 6, effect = 0, relay = 0.3, seed = 1) {
  set.seed(seed); t0 <- utc("2026-01-01"); n <- hours * 36000; tt <- t0 + (0:(n - 1)) / 10
  nt <- rpois(1, hours * 3600 * 5); ttr <- sort(runif(nt, t0, t0 + hours * 3600)); side <- sample(c(1, -1), nt, TRUE); size <- rexp(nt, 20)
  flow <- numeric(n); a <- tapply(side * size, findInterval(ttr, tt), sum); flow[as.integer(names(a))] <- a
  past <- c(0, head(cumsum(flow) - c(rep(0, 10), head(cumsum(flow), -10)), -1))      # flow over the previous second
  p <- 50000 * exp(cumsum(rnorm(n, 0, 3e-5) + effect * past))
  price_at <- function(w) p[pmax(findInterval(w, tt), 1)]
  ns <- function(x) bit64::as.integer64(round(x * 1e9))
  put <- function(table, d) { f <- file.path(dir, table, "date=2026-01-01"); dir.create(f, recursive = TRUE); write_parquet(d, file.path(f, "part.parquet")) }
  put("trade", tibble(recv_ns = ns(ttr + .01), exchange = sample(setdiff(venues, "lmax"), nt, TRUE), trade_id = as.character(seq_len(nt)),
                      size, taker_side = ifelse(side > 0, "buy", "sell"), is_replay = FALSE))
  q <- bind_rows(lapply(venues, function(v) { w <- t0 + runif(1, 0, .2) + seq(0, hours * 3600 - .2, by = .2); m <- price_at(w) * exp(rnorm(length(w), 0, 5e-6))
    tibble(recv_ns = ns(w + .01), exchange = v, bid = m - .5, bid_size = rexp(length(w)), ask = m + .5, ask_size = rexp(length(w))) }))
  put("quote", q[order(q$recv_ns), ])
  src <- t0 + seq(.2, hours * 3600, by = .2)
  put("kalshi_index_5hz", tibble(recv_ns = ns(src + relay), source_ts_ms = bit64::as.integer64(round(src * 1000)), value = price_at(src)))
  t0
}
o <- e7s_settings; o$block <- 3600; o$boot <- 600; o$draws <- 200

test_that("the consolidated price is the median of fresh, usable quotes", {
  q <- function(v, t, bid, valid = TRUE) tibble(t, bid, ask = bid + 1, bid_size = 1, ask_size = 2, valid, exchange = v)
  quotes <- split(bind_rows(q("coinbase", 100, 10), q("kraken", 100, 20), q("gemini", 100, 40), q("lmax", 100, 1000), q("lmax", 105, 30, FALSE)), factor(c("coinbase", "kraken", "gemini", "lmax", "lmax"), venues))
  r <- consolidated(quotes, c(101, 106, 111), o)
  expect_equal(r$venues, c(4, 3, 0))                         # lmax's newer quote is unusable, then everything is stale
  expect_equal(r$mid, c((20.5 + 40.5) / 2, 20.5, NA))        # the median ignores lmax's far-off price
  expect_equal(r$bid_size[1:2], c(4, 3)); expect_true(is.na(r$mid[3]))
})

test_that("targets follow the index by its own clock", {
  x <- list(path = tibble(src = seq(0, 100, by = .2), value = 100 * exp(seq(0, 100, by = .2) / 1e4)))
  y <- e7s_targets(x, c(10, 50), base = c(100, 100), o)
  expect_equal(y$y_1, c(11, 30), tolerance = 1e-9); expect_equal(y$y_60, c(30, NA))   # 51 and 70 bp are capped at 30; 110 s is past the end
})

dir <- tempfile(); t0 <- synth(dir)
test_that("recordings are read with replays and repeats dropped", {
  x <- load_e7s(dir, t0, t0 + 3600)
  expect_true(all(c("trades", "quotes", "known", "path") %in% names(x))); expect_equal(length(x$quotes), 7)
  expect_false(is.unsorted(x$trades$t)); expect_true(all(x$known$t - x$known$src > .29))
})

test_that("inputs never use data received after their cutoff", {
  x <- load_e7s(dir, t0, t0 + 3 * 3600); times <- t0 + 3601:3700; cut <- max(times) - o$delay
  a <- e7s_features(x, times, o)
  y <- x; y$trades <- y$trades[y$trades$t <= cut, ]; y$known <- y$known[y$known$t <= cut, ]
  y$quotes <- lapply(y$quotes, function(q) { k <- q$t > cut; q$bid[k] <- q$bid[k] + 500; q$ask[k] <- q$ask[k] + 500; q })
  expect_equal(e7s_features(y, times, o), a)
})

test_that("a planted signal is found, and noise is not", {
  run <- function(dir) {
    d <- bind_rows(lapply(0:5, function(h) build_block(dir, t0 + h * 3600, t0 + (h + 1) * 3600, o))); g <- e7s_groups(o)
    d <- d[complete.cases(d[, c(g$all, "y_1")]), ]; test <- d$time >= t0 + 3 * 3600
    sapply(c("flow", "lead"), function(n) { p <- walk_e7s(d, g[[n]], d$y_1, test, o); k <- !is.na(p); score_r2(d$y_1[k], p[k], d$time[k], o = o) })
  }
  noise <- run(dir); planted <- run({ d2 <- tempfile(); synth(d2, effect = 2e-5, seed = 2); d2 })
  expect_gt(planted["low", "flow"], 0)                     # flow moves the price, and is found
  expect_lt(noise["r2", "flow"], .005); expect_lte(noise["low", "flow"], 0)
  expect_gt(noise["low", "lead"], 0)                       # the index arrives 0.3 s late, so the exchanges lead it
})
test_that("the settlement is the average of prints T-60 to T-1, and only prints already received count", {
  src <- (18000:36500) / 5; value <- 100 + src / 1000              # stamped every 0.2 s, as recorded (whole milliseconds)
  ix <- list(path = tibble(src, value), known = tibble(t = src + .3, src, value))
  s <- settlements(ix)
  expect_equal(s$close, 7200)                                        # the 3600 close has no recorded window
  expect_equal(s$settle, mean(100 + (7140:7199) / 1000))
  w <- window_seen(ix$known, 7200, 7170.25)                          # the print stamped 7170 arrives at 7170.3
  expect_equal(w[["n"]], 30); expect_equal(w[["sum"]], sum(100 + (7140:7169) / 1000))
})

test_that("the drift adds each print's forecast, using the 60-second forecast beyond a minute", {
  d <- c(1, 5, 10, 30, 60)                                           # h bp at h seconds, so h dollars on a $10,000 index
  expect_equal(drift_dollars(1e4, 300, d, o), 60)                    # every print is over a minute away
  expect_equal(drift_dollars(1e4, 61, d, o), mean(1:60))
  expect_equal(drift_dollars(1e4, 60, d, o), sum(1:59) / 60)         # the print stamped now is already published
  expect_equal(drift_dollars(1e4, 5, d, o), sum(1:4) / 60)
  expect_equal(drift_dollars(1e4, 1, d, o), 0); expect_equal(drift_dollars(1e4, 30, c(NA, d[-1]), o), 0)
})

test_that("a right drift forecast improves the settlement score, a wrong one hurts, and none changes nothing", {
  set.seed(3); src <- (1:(5 * 3600 * 5)) / 5; mu <- 1e-5 / 5                 # the index drifts 0.1 bp a second
  value <- 50000 * exp(cumsum(rnorm(length(src), mu, 1e-5)))
  ix <- list(path = tibble(src, value), known = tibble(t = src + .05, src, value))
  times <- as.vector(outer(seq(3600, 18000, 3600), unlist(o$checkpoints), "-"))
  mk <- function(name, d) { p <- tibble(time = times, model = name); for (i in seq_along(o$horizons)) p[[paste0("d_", o$horizons[i])]] <- d[i]; p }
  true <- 1e4 * 5 * mu * o$horizons
  r <- settle_e7s(ix, bind_rows(mk("right", true), mk("wrong", -true), mk("none", rep(NA, 5))), o); sc <- score_settle(r, o)
  expect_gte(n_distinct(r$close), 4); expect_equal(sort(unique(r$left)), sort(unlist(o$checkpoints, use.names = FALSE)))
  expect_true(all(sc$est[sc$model == "right"] > 0)); expect_true(all(sc$est[sc$model == "wrong"] < 0))
  expect_true(all(r$gain[r$model == "none"] == 0))
  expect_true(settle_passes(sc[sc$model == "right", ])); expect_false(settle_passes(sc[sc$model == "wrong", ]))
  expect_lt(abs(mean(r$z[r$model == "none"])), 1)                    # the zero-drift price is roughly centered
})
cat("ok\n")
