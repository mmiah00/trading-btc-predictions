# Experiment E7-S (plan Sections 6.5 and 13): do order flow, book imbalance, and the exchanges' own prices predict
# the index over the next 1 to 60 seconds? Inputs are defined in research/registry/features.csv:
# s_flow, s_depth_imbalance, s_flow_depth, s_lead, and s_gap.
suppressMessages({ library(dplyr); library(arrow); library(glmnet) })

# Fixed before testing. Changing any of these makes a new variant (registry rule 2).
e7s_settings <- list(
  horizons = c(1, 5, 10, 30, 60),  # seconds ahead
  delay = 0.1,                      # the model's data stops this long before each decision
  late = 1,                         # the test is repeated with data this much older, to screen out stale prices
  flow = c(1, 5, 15, 60),           # seconds of trades in s_flow
  usual = 3600,                     # flow is compared with the past hour's volume
  stale = 10,                       # quotes older than this many seconds are left out, as in BRTI methodology v17.0
  min_venues = 3,                   # fewer fresh exchanges than this: no consolidated price
  index_stale = 5,                  # the last index value the model has must be at most this old
  index_gap = 2,                    # the index must have printed within this many seconds of the target time
  cap = 10, cap_bp = 50, cap_target = 30,
  block = 86400,                    # walk-forward: each day (UTC) is predicted from the days before it
  fit_every = 5,                    # models are fitted on every 5th second; neighbouring seconds overlap heavily
  boot = 3600,                      # intervals resample whole hours
  test_from = "2026-12-28",         # recordings before this build and check the code; they are not the test
  test_days = 14, holdout_days = 7, # evaluated on 2026-12-28 to 2027-01-10; 2027-01-11 to 2027-01-17 held out and used once
  draws = 1000,
  version = "v1"                    # cached days are kept per version
)
venues <- c("bitstamp", "bullish", "coinbase", "cryptocom", "gemini", "kraken", "lmax")
e7s_groups <- function(o = e7s_settings) {
  g <- list(flow = paste0("s_flow_", o$flow), depth = "s_depth_imbalance", flow_depth = "s_flow_depth", lead = c("s_lead_1", "s_lead_5", "s_gap"))
  c(g, list(all = unlist(g, use.names = FALSE)))
}
cap <- function(x, k) pmin(pmax(x, -k), k)
bp <- function(a, b) 1e4 * log(a / b)
utc <- function(x) as.numeric(as.POSIXct(x, tz = "UTC"))

# Recorded trades, quotes, and index values received from `from` to `to` (seconds since 1970).
load_e7s <- function(dir, from, to) {
  get <- function(table, cols) {
    p <- file.path(dir, table); if (!dir.exists(p)) stop("no ", table, " table in ", dir, ": run research/convert/convert.R")
    days <- format(as.Date(as.POSIXct(c(from - 86400, to + 86400), origin = "1970-01-01", tz = "UTC")))  # files are filed by their start date
    x <- open_dataset(p) |> filter(date >= days[1], date <= days[2]) |> select(all_of(cols)) |> collect()
    x$t <- as.numeric(x$recv_ns %/% 1000L) / 1e6; x <- x[   # through microseconds, which a double holds exactly
x$t >= from & x$t < to, setdiff(names(x), "recv_ns")]; x[order(x$t), ]
  }
  tr <- get("trade", c("recv_ns", "exchange", "trade_id", "size", "taker_side", "is_replay"))
  # Trades sent again on reconnecting are dropped, and so are LMAX's, which carry no side.
  tr <- tr[!tr$is_replay & !is.na(tr$taker_side) & tr$size > 0, ]; tr <- tr[!duplicated(tr[, c("exchange", "trade_id")]), ]
  tr$signed <- ifelse(tr$taker_side == "buy", tr$size, -tr$size)
  q <- get("quote", c("recv_ns", "exchange", "bid", "bid_size", "ask", "ask_size"))
  # A bad quote is kept, marked unusable, so the exchange drops out instead of falling back on an older quote.
  q$valid <- is.finite(q$bid) & is.finite(q$ask) & q$bid < q$ask & q$bid_size > 0 & q$ask_size > 0
  ix <- get("kalshi_index_5hz", c("recv_ns", "source_ts_ms", "value")); ix <- ix[ix$value > 0, ]
  ix$src <- as.numeric(ix$source_ts_ms) / 1000
  path <- ix[order(ix$src, ix$t), ]; path <- path[!duplicated(path$src), c("src", "value")]
  list(trades = tr, quotes = split(q, factor(q$exchange, venues)), known = ix[, c("t", "src", "value")], path = path,
       from = max(from, min(q$t[1], ix$t[1], Inf, na.rm = TRUE)), to = to)
}

# The median mid of the exchanges with a fresh, usable quote at each time `u`, and their summed best-quote sizes.
consolidated <- function(quotes, u, o = e7s_settings) {
  n <- length(u); M <- BS <- AS <- matrix(NA_real_, n, length(venues))
  for (v in seq_along(venues)) {
    q <- quotes[[venues[v]]]; if (is.null(q) || !nrow(q)) next
    j <- findInterval(u, q$t); ok <- j > 0; ok[ok] <- u[ok] - q$t[j[ok]] <= o$stale & q$valid[j[ok]]
    M[ok, v] <- (q$bid[j[ok]] + q$ask[j[ok]]) / 2; BS[ok, v] <- q$bid_size[j[ok]]; AS[ok, v] <- q$ask_size[j[ok]]
  }
  k <- rowSums(!is.na(M)); s <- matrix(M[order(row(M), M)], n, byrow = TRUE)   # each row sorted, missing values last
  i <- which(k > 0); med <- rep(NA_real_, n)
  med[i] <- (s[cbind(i, floor((k[i] + 1) / 2))] + s[cbind(i, ceiling((k[i] + 1) / 2))]) / 2
  list(mid = ifelse(k >= o$min_venues, med, NA), bid_size = ifelse(k >= o$min_venues, rowSums(BS, na.rm = TRUE), NA),
       ask_size = ifelse(k >= o$min_venues, rowSums(AS, na.rm = TRUE), NA), venues = k)
}

# Inputs at each decision time, from data received at least `delay` seconds earlier. `base` is the last index value
# the model has seen, which every prediction is measured from.
e7s_features <- function(x, times, o = e7s_settings, delay = o$delay) {
  u <- times - delay; tr <- x$trades
  cs <- c(0, cumsum(tr$signed)); ca <- c(0, cumsum(tr$size)); at <- function(c, w) c[findInterval(w, tr$t) + 1]
  net <- function(k) at(cs, u) - at(cs, u - k)
  usual <- (at(ca, u) - at(ca, u - o$usual)) / o$usual; usual[u - o$usual < x$from | usual <= 0] <- NA
  f <- tibble(time = times)
  for (k in o$flow) f[[paste0("s_flow_", k)]] <- cap(net(k) / (usual * k), o$cap)
  now <- consolidated(x$quotes, u, o); m1 <- consolidated(x$quotes, u - 1, o)$mid; m5 <- consolidated(x$quotes, u - 5, o)$mid
  f$s_depth_imbalance <- (now$bid_size - now$ask_size) / (now$bid_size + now$ask_size)
  f$s_flow_depth <- ifelse(is.na(usual), NA, cap(net(5) / ((now$bid_size + now$ask_size) / 2), o$cap))
  f$s_lead_1 <- cap(bp(now$mid, m1), o$cap_bp); f$s_lead_5 <- cap(bp(now$mid, m5), o$cap_bp)
  j <- findInterval(u, x$known$t); fresh <- j > 0; fresh[fresh] <- u[fresh] - x$known$t[j[fresh]] <= o$index_stale
  f$base <- ifelse(fresh, x$known$value[pmax(j, 1)], NA)
  f$s_gap <- cap(bp(now$mid, f$base), o$cap_bp)
  f$venues <- now$venues
  f
}

# The index k seconds after each decision, by the index's own clock, against `base`, in basis points.
e7s_targets <- function(x, times, base, o = e7s_settings) {
  p <- x$path; n <- nrow(p); y <- list()
  for (k in o$horizons) {
    w <- times + k; j <- findInterval(w, p$src); ok <- j > 0 & j < n
    ok[ok] <- p$src[j[ok] + 1] - p$src[j[ok]] <= o$index_gap & w[ok] - p$src[j[ok]] <= o$index_gap
    y[[paste0("y_", k)]] <- ifelse(ok, cap(bp(p$value[pmax(j, 1)], base), o$cap_target), NA)
  }
  as_tibble(y)
}

# One row per second from `from` to `to`, each block read with an extra hour before it for the flow inputs.
# Columns ending in _late are the same inputs from data `late` seconds old. They predict the same moves (y_*), so the
# check shows what is left of a signal for a slower system.
build_block <- function(dir, from, to, o = e7s_settings) {
  x <- load_e7s(dir, from - o$usual - 60, to + max(o$horizons) + 60)
  start <- max(from, ceiling(x$from + o$usual + 60)); if (start >= to) return(NULL)
  times <- seq(start, to - 1, by = 1)
  f <- e7s_features(x, times, o); late <- e7s_features(x, times, o, o$late)
  names(late) <- paste0(names(late), "_late")
  bind_cols(f, e7s_targets(x, times, f$base, o), late[, -1])
}

# Builds or reuses one file per day (UTC) in `cache`. The last, unfinished day is always rebuilt.
build_e7s <- function(dir, cache, o = e7s_settings) {
  ix <- open_dataset(file.path(dir, "kalshi_index_5hz")) |> summarise(lo = min(recv_ns), hi = max(recv_ns)) |> collect()
  lo <- as.numeric(ix$lo %/% 1000L) / 1e6; hi <- as.numeric(ix$hi %/% 1000L) / 1e6 - max(o$horizons) - 60
  dir.create(cache, recursive = TRUE, showWarnings = FALSE)
  days <- seq(floor(lo / o$block) * o$block, hi, by = o$block)
  bind_rows(lapply(days, function(d) {
    file <- file.path(cache, sprintf("%s_%s.parquet", o$version, format(as.POSIXct(d, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%d")))
    whole <- d + o$block <= hi
    if (whole && file.exists(file)) return(read_parquet(file))
    b <- build_block(dir, max(d, lo), min(d + o$block, hi), o); if (is.null(b)) return(NULL)
    if (whole) write_parquet(b, file)
    b
  }))
}

# Walk-forward predictions of `y` from `cols`: each block is predicted from the blocks before it. Inputs are
# standardized on the training data, and there is no intercept, so with no information the prediction is no change.
walk_e7s <- function(d, cols, y, test, o = e7s_settings) {
  blk <- floor(d$time / o$block); pred <- rep(NA_real_, nrow(d))
  for (b in sort(unique(blk[test]))) {
    tr <- which(blk < b); tr <- tr[seq(1, length(tr), by = o$fit_every)]; te <- which(blk == b & test)
    if (length(tr) < 1000) next
    X <- as.matrix(d[tr, cols]); mu <- colMeans(X); s <- apply(X, 2, sd); s[!is.finite(s) | s == 0] <- 1
    Z <- sweep(sweep(X, 2, mu), 2, s, "/")
    beta <- if (length(cols) == 1) sum(Z * y[tr]) / sum(Z^2) else {
      # The penalty is the one that predicts best in time-ordered folds inside the training data.
      folds <- ceiling(5 * seq_along(tr) / length(tr))
      as.numeric(coef(cv.glmnet(Z, y[tr], alpha = 0, intercept = FALSE, standardize = FALSE, foldid = folds), s = "lambda.min"))[-1]
    }
    pred[te] <- drop(sweep(sweep(as.matrix(d[te, cols]), 2, mu), 2, s, "/") %*% beta)
  }
  pred
}

# Out-of-sample R^2 against predicting no change (or, with `ref`, the gain over another model's predictions),
# with a 95% interval from resampling whole hours.
score_r2 <- function(y, p, time, ref = 0, o = e7s_settings) {
  h <- floor(time / o$boot); a <- tapply((y - ref)^2 - (y - p)^2, h, sum); s <- tapply(y^2, h, sum)
  set.seed(1); b <- replicate(o$draws, { i <- sample.int(length(a), replace = TRUE); sum(a[i]) / sum(s[i]) })
  c(r2 = sum(a) / sum(s), low = unname(quantile(b, .025)), high = unname(quantile(b, .975)))
}
