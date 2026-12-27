# Nowcast candidates (plan Section 6.4) and tracking error (Section 6.8), measured on our own recordings.
# A candidate estimates the index right now from data already received. The truth is the index value stamped at
# that moment, which arrives a fraction of a second later.
source("research/e7s/functions.R")

# Each exchange's latest usable mid at times u, one column per exchange; NA if older than o$stale seconds.
venue_mids <- function(quotes, u, o = e7s_settings) {
  sapply(venues, function(v) {
    q <- quotes[[v]]; out <- rep(NA_real_, length(u)); if (is.null(q) || !nrow(q)) return(out)
    j <- findInterval(u, q$t); ok <- j > 0; ok[ok] <- u[ok] - q$t[j[ok]] <= o$stale & q$valid[j[ok]]
    out[ok] <- (q$bid[j[ok]] + q$ask[j[ok]]) / 2; out
  })
}

# The candidates at times u, each from data received by then.
#   relay              the last index value received from Kalshi
#   coinbase_bitstamp  the average of the two mids, as paper trading uses (there from REST tickers)
#   median_all         the median mid of the fresh exchanges (at least 3), as in E7-S
#   mean_all           their plain average (at least 3)
nowcast_candidates <- function(x, u, o = e7s_settings) {
  M <- venue_mids(x$quotes, u, o); k <- rowSums(!is.na(M))
  j <- findInterval(u, x$known$t); fresh <- j > 0; fresh[fresh] <- u[fresh] - x$known$t[j[fresh]] <= o$index_stale
  cb <- M[, "coinbase"]; bs <- M[, "bitstamp"]
  tibble(time = u, relay = ifelse(fresh, x$known$value[pmax(j, 1)], NA), coinbase_bitstamp = (cb + bs) / 2,
         median_all = consolidated(x$quotes, u, o)$mid, mean_all = ifelse(k >= o$min_venues, rowMeans(M, na.rm = TRUE), NA)) |>
    bind_cols(as_tibble(M, .name_repair = ~ paste0("venue_", venues)))
}

# The index stamped at or just before each time u (within a second), by the index's own clock.
index_at <- function(x, u) {
  j <- findInterval(u, x$path$src); ok <- j > 0; ok[ok] <- u[ok] - x$path$src[j[ok]] <= 1
  ifelse(ok, x$path$value[pmax(j, 1)], NA)
}

# How far each candidate is from the index, in dollars: average (bias), spread, and typical size.
nowcast_errors <- function(cand, truth, cols) {
  bind_rows(lapply(cols, function(v) { e <- cand[[v]] - truth; e <- e[is.finite(e)]
    tibble(source = v, seconds = length(e), bias = mean(e), sd = sd(e), rmse = sqrt(mean(e^2)), median_abs = median(abs(e)),
           p95_abs = unname(quantile(abs(e), .95)), within_5 = mean(abs(e) <= 5)) }))
}

# Settlement averages rebuilt from each candidate at the 60 window seconds (T-60 to T-1), against the one from
# the index itself, which matched Kalshi's official value to the cent on every event checked. In basis points.
settlement_errors <- function(x, cols, o = e7s_settings) {
  s <- settlements(x); if (!nrow(s)) return(tibble())
  bind_rows(lapply(seq_len(nrow(s)), function(i) {
    sec <- s$close[i] - 60:1; c <- nowcast_candidates(x, sec, o)
    tibble(close = s$close[i], source = cols, error_bp = vapply(cols, function(v) { a <- c[[v]]; if (anyNA(a)) NA_real_ else 1e4 * log(mean(a) / s$settle[i]) }, 0))
  }))
}
