# E1 calculations (docs/COMPLETE-PLAN.md, Section 9). No file access here, so tests can use made-up markets.
# Times are seconds, prices are dollars, and everything is timed by when our server received it.
suppressMessages({ library(dplyr); library(pricingcore) })

compile_book <- function(dir) {
  Sys.setenv(USE_CXX20 = "1")
  cache <- file.path(dir, ".cache")
  dir.create(cache, showWarnings = FALSE)
  Rcpp::sourceCpp(file.path(dir, "book.cpp"), cacheDir = cache, env = globalenv())
}

# Fixed before looking at two weeks of data. Changing these after seeing results invites false positives.
e1_settings <- list(
  move_usd = c(5, 10, 20), move_sec = c(1, 5),   # a move: at least this many dollars within this many seconds
  cooldown = 30,                                 # after a move, ignore new ones for this long
  delays = c(0, 0.25, 0.5, 1, 2, 5, 10, 30),     # when to look at Kalshi's mid
  reaction = c(0.05, 0.1, 0.25, 0.5, 1, 2),      # when our order would arrive
  markout = c(30, 60),                           # when to check whether the move held
  nu = 5, max_spread = 0.05, max_z = 3,
  min_left = 60,                                 # the final minute has too few quotes to fit; E3 covers it
  max_left = 3600, max_contracts = 100, step = 0.05
)

fee <- function(price, n) ceiling(round(7 * n * price * (1 - price), 6)) / 100 / n   # taker fee per contract

# Value of the latest update at or before each time; NA if older than `max_age`.
last_known <- function(t, v, at, max_age = Inf) {
  i <- findInterval(at, t)
  out <- c(NA, v)[i + 1]
  out[i == 0 | at - c(NA, t)[i + 1] > max_age] <- NA
  out
}

# BTC price estimates on a regular time grid.
#   index      Kalshi's relayed index, five times a second
#   coinbase   Coinbase's mid, shifted to the index's level
#   combined   median of all exchanges' mids, each shifted to the index's level
# The shift is the average difference over the past minute, so it never uses the future.
nowcasts <- function(grid, index, quotes, step) {
  idx <- last_known(index$t, index$value, grid, 5)
  w <- round(60 / step)
  trailing <- function(x) {
    ok <- !is.na(x)
    s <- c(0, cumsum(ifelse(ok, x, 0))); n <- c(0, cumsum(ok))
    k <- seq_along(x); from <- pmax(k - w, 0)
    m <- (s[k + 1] - s[from + 1]) / (n[k + 1] - n[from + 1])
    ifelse(n[k + 1] - n[from + 1] < w / 6, NA, m)
  }
  shifted <- sapply(quotes, function(q) {
    m <- last_known(q$t, (q$bid + q$ask) / 2, grid, 30)
    m - trailing(m - idx)
  })
  # No estimate while the index is stale: something is wrong with the connection.
  shifted[is.na(idx), ] <- NA
  list(index = idx,
       coinbase = if ("coinbase" %in% colnames(shifted)) shifted[, "coinbase"] else rep(NA_real_, length(grid)),
       combined = apply(shifted, 1, median, na.rm = TRUE))
}

# How far a price estimate runs ahead of the relayed index: the lag at which its one-second changes
# match the index's best. Positive means it moves first.
lead_time <- function(x, idx, step, lags = seq(-1, 3, by = 0.1)) {
  k <- round(1 / step); n <- length(idx)
  d <- function(v) c(rep(NA, k), v[(k + 1):n] - v[1:(n - k)])
  dx <- d(x); di <- d(idx)
  r <- sapply(round(lags / step), function(l) {
    i <- seq_len(n); j <- i - l
    ok <- j >= 1 & j <= n
    suppressWarnings(cor(di[i[ok]], dx[j[ok]], use = "complete.obs"))
  })
  if (all(is.na(r))) return(c(lead = NA, cor = NA))
  c(lead = lags[which.max(r)], cor = max(r, na.rm = TRUE))
}

find_moves <- function(grid, s, usd, secs, cooldown, step) {
  k <- round(secs / step)
  ds <- c(rep(NA, k), s[(k + 1):length(s)] - s[1:(length(s) - k)])
  hits <- which(abs(ds) >= usd)
  keep <- integer(0); last <- -Inf
  for (i in hits) if (grid[i] - last >= cooldown) { keep <- c(keep, i); last <- grid[i] }
  data.frame(t0 = grid[keep], before = grid[keep] - secs, ds = ds[keep])
}

# Best bid and ask of market `m` at time `at`, both vectors.
quote_at <- function(top, m, at) {
  origin <- min(top$t) - 1; span <- 1e6
  i <- findInterval(m * span + pmax(at - origin, 0), top$market * span + top$t - origin)
  i[i > 0][top$market[i[i > 0]] != m[i > 0]] <- 0
  i[i == 0] <- NA
  top[i, c("bid", "bid_size", "ask", "ask_size")]
}

# One row per move and strike. `strikes` is ordered by market number; `won` is 1, 0, or NA per strike.
study_event <- function(grid, s, top, strikes, close, won, usd, secs, o = e1_settings) {
  mv <- find_moves(grid, s, usd, secs, o$cooldown, o$step)
  left <- close - mv$t0
  mv <- mv[left > o$min_left & left <= o$max_left - secs, ]
  if (!nrow(mv)) return(NULL)
  mv$move <- seq_len(nrow(mv))
  d <- merge(data.frame(market = seq_along(strikes), strike = strikes), mv)
  d <- d[order(d$move, d$strike), ]
  q <- quote_at(top, d$market, d$before)
  f <- fit_ladders(d$move, d$strike, q$bid, q$ask, nu = o$nu)
  f <- f[match(d$move, f$id), ]
  d$z <- (f$mean - d$strike) / f$sd
  d$mid0 <- (q$bid + q$ask) / 2
  # Outside the final minute, a move in BTC shifts the whole settlement average by the same amount.
  d$dfair <- shape_cdf(d$z + d$ds / f$sd, o$nu) - shape_cdf(d$z, o$nu)
  use <- f$ok & !f$crossed & !is.na(d$mid0) & q$ask - q$bid <= o$max_spread + 1e-9 & abs(d$z) <= o$max_z
  d <- d[which(use), ]; sd <- f$sd[which(use)]
  if (!nrow(d)) return(NULL)
  d$left <- close - d$t0
  mid_at <- function(at) { q <- quote_at(top, d$market, at); ifelse(at < close, (q$bid + q$ask) / 2, NA) }
  for (x in o$delays) {
    d[[paste0("dmid_", x)]] <- mid_at(d$t0 + x) - d$mid0
    # The same number if Kalshi tracked BTC perfectly, including what BTC did after the move.
    later <- s[pmin(round((d$t0 + x - grid[1]) / o$step) + 1, length(s))]
    now <- s[round((d$t0 - grid[1]) / o$step) + 1]
    d[[paste0("dbtc_", x)]] <- shape_cdf(d$z + (d$ds + later - now) / sd, o$nu) - shape_cdf(d$z, o$nu)
  }
  # A taker order decided at t0 with a limit price, arriving at t0 + r. It buys YES after a rise and NO
  # after a fall. Fair value starts from the mid, not the fitted curve, so fitting error is not counted as edge.
  up <- d$ds > 0
  side <- function(p) ifelse(up, p, 1 - p)
  fair <- side(pmin(pmax(d$mid0 + d$dfair, 0), 1))
  d$held <- side(won[d$market])
  for (x in o$markout) d[[paste0("mark_", x)]] <- side(mid_at(d$t0 + x))
  for (r in o$reaction) {
    q <- quote_at(top, d$market, d$t0 + r)
    price <- ifelse(up, q$ask, 1 - q$bid)
    n <- pmin(floor(ifelse(up, q$ask_size, q$bid_size)), o$max_contracts)
    edge <- fair - price - fee(price, pmax(n, 1))
    d[[paste0("cost_", r)]] <- ifelse(!is.na(edge) & edge > 1e-9 & n >= 1, price + fee(price, pmax(n, 1)), NA)
    d[[paste0("edge_", r)]] <- edge
    d[[paste0("n_", r)]] <- n
  }
  d$usd <- usd; d$secs <- secs
  d
}

# Average with a 95% interval from resampling whole events, since moves in one event are related.
by_event <- function(x, event, min_events = 10, draws = 2000) {
  ok <- !is.na(x); x <- x[ok]; event <- event[ok]
  if (!length(x)) return(c(mean = NA, low = NA, high = NA))
  s <- tapply(x, event, sum); n <- tapply(x, event, length)
  if (length(s) < min_events) return(c(mean = mean(x), low = NA, high = NA))
  set.seed(1)
  b <- replicate(draws, { i <- sample.int(length(s), replace = TRUE); sum(s[i]) / sum(n[i]) })
  c(mean = mean(x), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}
