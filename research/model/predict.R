#!/usr/bin/env Rscript
# Predicts the next hourly settlement and decides what to buy. It never places orders: decisions are saved as paper trades.
#   Rscript research/model/predict.R           predict and decide now (5 to 60 minutes before the hour)
#   Rscript research/model/predict.R score [file]    how the saved paper trades have done
source("research/history/sources.R"); source("research/model/functions.R"); source("research/calendar/calendar.R"); source("research/nowcast/live.R")
o <- model_settings
args <- commandArgs(trailingOnly = TRUE); dir <- file.path("data", "history"); log_file <- Sys.getenv("PAPER_LOG", file.path("data", "paper_trades.csv"))
usd <- function(x) paste0("$", formatC(x, format = "f", digits = 0, big.mark = ",")); cents <- function(x) ifelse(is.na(x), "-", sprintf("%.1f\u00a2", 100 * x))
has <- function(f) function(b) grepl(paste0('"', f, '"'), b, fixed = TRUE)

if (identical(args[1], "score")) {
  if (length(args) > 1) log_file <- args[2]
  if (!file.exists(log_file)) stop("no paper trades saved yet")
  d <- read.csv(log_file); d <- d[d$close < as.numeric(Sys.time()) - 300, ]; if (!nrow(d)) { cat("Nothing has settled yet.\n"); quit(status = 0) }
  value <- function(ev) { for (tier in c("markets", "historical/markets")) {
    m <- jsonlite::fromJSON(fetch(paste0(kalshi_url, tier, "?limit=1&event_ticker=", ev), 2, has("markets")))$markets
    if (NROW(m)) return(suppressWarnings(as.numeric(m$expiration_value[1]))) }; NA_real_ }
  ev <- unique(d$event); d$settled <- vapply(ev, value, 0)[match(d$event, ev)]
  d$profit <- ifelse(d$side == "", NA, as.numeric((d$settled > d$strike) == (d$side == "YES")) - d$cost)
  if (is.null(d$contracts)) d$contracts <- NA; d$contracts[is.na(d$contracts) & !is.na(d$profit)] <- 1   # before version 3: one contract
  d$dollars <- d$profit * d$contracts
  d$when <- ifelse(d$minutes_left > 22, "about 30 min", "about 15 min")
  if (is.null(d$version)) d$version <- 1
  d$version[is.na(d$version)] <- 1; if (is.null(d$nu)) d$nu <- o$nu; d$nu[is.na(d$nu)] <- o$nu
  print(tail(d[, c("event", "minutes_left", "center", "width", "settled", "side", "strike", "contracts", "cost", "dollars")], 20), row.names = FALSE)
  d$inside <- abs(d$settled - d$center) < d$width; hours <- round((max(d$close) - min(d$close)) / 3600) + 1
  cat(sprintf("\nHours covered: %d of %d. Settled within one width of the prediction: %.0f%% (a correct width gives about %.0f%%).\n",
              length(ev), hours, 100 * mean(d$inside, na.rm = TRUE), 100 * mean(inside_expected(d$nu[!is.na(d$inside)]))))
  # Both times of an hour bet on the same settlement, so they are reported apart and never added together.
  # Each model version is reported apart too. Version 2 added the weekend correction; version 3 trusts the model
  # partly (the trust column), skips strikes near Kalshi's center, and sizes trades for the account. Version 4 centers
  # on the index Kalshi relays (center_source) and skips hours with a scheduled release. Version 5 buys one contract per
  # trade; version 6 charges Kalshi's fee as it is (rounded up to $0.0001, not to the cent).
  for (v in sort(unique(d$version))) for (w in unique(d$when)) { k <- d$version == v & d$when == w; t <- d$profit[k & !is.na(d$profit)]; n <- length(t)
    if (!any(k)) next
    cat(sprintf("version %d, %s before: %d decisions, %d trades", v, w, sum(k), n))
    if (n >= 30) { e <- 2 * sd(t) / sqrt(n); cat(sprintf(", average after fees %s per contract, likely between %s and %s", cents(mean(t)), cents(mean(t) - e), cents(mean(t) + e))) } else if (n) cat(sprintf(", average after fees %s per contract", cents(mean(t))))
    if (n) { tot <- sum(d$dollars[k], na.rm = TRUE); cat(sprintf(", %s$%.2f in all on %.0f contracts", if (tot < 0) "-" else "+", abs(tot), sum(d$contracts[k], na.rm = TRUE))) }
    cat("\n") }
  if (length(ev) < 300) cat("Too few hours to judge yet: aim for several hundred.\n")
  quit(status = 0)
}

model_file <- file.path(dir, "model.rds"); if (!file.exists(model_file)) stop("run research/model/fit.R first")
model <- readRDS(model_file); now <- as.numeric(Sys.time())
if (now - model$fitted_to > 45 * 86400) cat("The model is over 45 days old: rerun update.R and fit.R.\n")
close <- ceiling(now / 3600) * 3600; last <- floor(now / 60) * 60 - 60
# Scheduled releases (CPI, jobs, FOMC) inside this hour: nothing is traded until the width model handles them
# (w_release, Decision 29). The calendar must reach well past today.
rel <- load_releases(); release <- rel$release[rel$time >= close - 3600 & rel$time < close]
if (calendar_end(rel) < now + 45 * 86400) cat(sprintf("The release calendar ends on %s: add the coming dates to %s.\n",
  format(as.POSIXct(calendar_end(rel), origin = "1970-01-01", tz = "America/New_York"), "%Y-%m-%d"), calendar_file))
recent <- function(s) { s <- candle_sources[[s]]; a <- seq(last - 8 * 86400, last, by = 60 * s$page)
  d <- do.call(rbind, lapply(fetch(s$url(a, pmin(a + 60 * (s$page - 1), last)), s$per_sec, s$ok), s$parse)); d <- d[order(d$start), ]
  d <- d[!duplicated(d$start) & d$start <= last & d$volume > 0, ]; d$avg <- (d$open + d$high + d$low + d$close) / 4; d }
m <- build_minutes(recent("coinbase"), recent("bitstamp"))
if (last - max(m$start) > 120) stop("recent BTC prices are missing; try again shortly")
var <- live_variance(model, m, close)
# Prices last and together, so BTC and Kalshi are compared at the same moment.
tick <- fetch(c("https://api.exchange.coinbase.com/products/BTC-USD/ticker", "https://www.bitstamp.net/api/v2/ticker/btcusd/",
                sprintf("%smarkets?series_ticker=KXBTCD&status=open&limit=1000&min_close_ts=%.0f&max_close_ts=%.0f", kalshi_url, close - 1, close + 1)), 4)
mid <- function(b) { q <- jsonlite::fromJSON(b); (as.numeric(q$bid) + as.numeric(q$ask)) / 2 }
spot <- mean(c(mid(tick[1]), mid(tick[2]))); k <- jsonlite::fromJSON(tick[3])$markets
if (!NROW(k)) stop("no open Kalshi event settles at the next hour")
k <- k[order(k$floor_strike), ]; q <- function(x, empty) { v <- as.numeric(x); ifelse(v == empty, NA, v) }
# No direction signal has passed its test (direction.R), so the prediction is centered on BTC's price now.
left <- (close - as.numeric(Sys.time())) / 60
cal <- if (is.null(model$calibration)) c(scale = 1, nu = o$nu) else calibration_for(model$calibration, left, close)[1, ]
# The center is the last index value Kalshi relayed, read from the recorder on this machine; the exchange average is
# the fallback (research/nowcast/nowcast.R: within $1.59 of the index against $3.52, and the average ran $1.89 high).
relay <- latest_relay(); center <- if (is.null(relay)) spot else relay$value; center_source <- if (is.null(relay)) "exchanges" else "relay"
width <- center * sqrt(var) * cal[["scale"]]; nu <- cal[["nu"]]
bid <- q(k$yes_bid_dollars, 0); ask <- q(k$yes_ask_dollars, 1)
# Kalshi's own center and width. Strikes near its center are not traded until a speed or direction test passes (Decision 4),
# and quotes crossed across strikes stop trading altogether (Decision 35).
kf <- fit_ladder(k$floor_strike, bid, ask, nu = o$nu); fitted <- isTRUE(kf$ok) && !isTRUE(kf$crossed)
z <- if (fitted) (kf$mean - k$floor_strike) / kf$sd else rep(NA_real_, nrow(k))
trust <- if (is.null(model$trust)) 1 else model$trust
d <- decide(k$floor_strike, bid, ask, center, width, trust = trust, nu = nu, allowed = tradeable(z) & !length(release)); d$near <- !tradeable(z)

cat(sprintf("%s, %.0f minutes left. BTC is %s on Coinbase and Bitstamp.\n", k$event_ticker[1], left, usd(spot)))
cat(if (is.null(relay)) "Kalshi's relayed index isn't readable here, so the center is the exchange average.\n" else
  sprintf("The index Kalshi relays is %s (%.0f s old); the prediction is centered on it.\n", usd(relay$value), relay$age))
cat(sprintf("Prediction: %s, give or take %s%s.", usd(center), usd(width), if (nu < o$nu - .01) ", with weekend tails" else ""))
cat(if (isTRUE(kf$ok)) sprintf("   Kalshi implies: %s, give or take %s.\n", usd(kf$mean), usd(kf$sd)) else "\n")
if (!fitted) cat(if (isTRUE(kf$crossed)) "Kalshi's quotes are crossed across strikes, so nothing is traded this time.\n" else "Kalshi's prices could not be fitted, so nothing is traded this time.\n")
if (length(release)) cat(sprintf("A scheduled release falls in this hour (%s), so nothing is traded until the width model handles releases.\n", paste(unique(release), collapse = ", ")))
cat(sprintf("Trust in the model against Kalshi's price: %.0f%%. Strikes within %.1f of Kalshi's widths of its center are not traded.\n", 100 * trust, o$near))
cat(sprintf("Sized for a $%.0f account: %s, at most $%.2f on one event.\n\n", o$bankroll,
            if (is.null(o$fixed)) "a quarter of the Kelly stake" else sprintf("%d contract%s per trade", o$fixed, if (o$fixed == 1) "" else "s"), o$bankroll * o$event_cap))
show <- d[order(abs(d$strike - center))[seq_len(min(10, nrow(d)))], ]; show <- rbind(show, d[d$buy & !d$strike %in% show$strike, ]); show <- show[order(show$strike), ]
print(data.frame(above = usd(show$strike + .01), model = sprintf("%.0f%%", 100 * show$model_yes), trusted = sprintf("%.0f%%", 100 * show$p), kalshi_bid = cents(show$bid),
                 kalshi_ask = cents(show$ask), best_side = show$side, edge = cents(show$edge),
                 decision = ifelse(show$buy, paste("BUY", show$side), ifelse(show$near, "near the money", ""))), row.names = FALSE)
b <- d[d$buy, ]; none <- !nrow(b)
cat(if (none && length(release)) "\nDecision: don't buy. A scheduled release falls in this hour.\n" else if (none) "\nDecision: don't buy. No contract is worth its price.\n" else
  sprintf("\nDecision (paper only): buy %d %s on \"above %s\" at %s each including the fee, $%.2f in all. Trusting the model %.0f%%, it gives it %.0f%%.\n",
          b$contracts, b$side, usd(b$strike + .01), cents(b$cost), b$contracts * b$cost, 100 * trust, 100 * b$p_win))
row <- data.frame(made = round(now), event = k$event_ticker[1], close, minutes_left = round(left, 1), spot = round(spot, 2), center = round(center, 2), width = round(width, 2),
                  kalshi_center = round(kf$mean, 2), kalshi_width = round(kf$sd, 2), side = if (none) "" else b$side, strike = if (none) NA else b$strike,
                  cost = if (none) NA else round(b$cost, 4), p_win = if (none) NA else round(b$p_win, 4), nu = round(nu, 3), version = if (is.null(model$version)) 1 else model$version,
                  trust = round(trust, 3), kalshi_z = if (none) NA else round(z[d$buy], 2), contracts = if (none) 0 else b$contracts, bankroll = o$bankroll,
                  release = paste(unique(release), collapse = " "), center_source)
# Older files lack the newer columns; add them as empty so every decision stays in one file.
if (file.exists(log_file) && !identical(names(read.csv(log_file, nrows = 1)), names(row))) {
  old <- read.csv(log_file); write.csv(bind_rows(old, row[0, ])[, names(row)], log_file, row.names = FALSE)
}
write.table(row, log_file, append = file.exists(log_file), sep = ",", row.names = FALSE, col.names = !file.exists(log_file))
