#!/usr/bin/env Rscript
# Predicts the next hourly settlement and decides what to buy. It never places orders: decisions are saved as paper trades.
#   Rscript research/model/predict.R           predict and decide now (5 to 60 minutes before the hour)
#   Rscript research/model/predict.R score     how the saved paper trades have done
source("research/history/sources.R"); source("research/model/functions.R"); o <- model_settings
args <- commandArgs(trailingOnly = TRUE); dir <- file.path("data", "history"); log_file <- file.path("data", "paper_trades.csv")
usd <- function(x) paste0("$", formatC(x, format = "f", digits = 0, big.mark = ",")); cents <- function(x) ifelse(is.na(x), "-", sprintf("%.1f\u00a2", 100 * x))
has <- function(f) function(b) grepl(paste0('"', f, '"'), b, fixed = TRUE)

if (identical(args[1], "score")) {
  if (!file.exists(log_file)) stop("no paper trades saved yet")
  d <- read.csv(log_file); d <- d[d$close < as.numeric(Sys.time()) - 300, ]; if (!nrow(d)) { cat("Nothing has settled yet.\n"); quit(status = 0) }
  value <- function(ev) { for (tier in c("markets", "historical/markets")) {
    m <- jsonlite::fromJSON(fetch(paste0(kalshi_url, tier, "?limit=1&event_ticker=", ev), 2, has("markets")))$markets
    if (NROW(m)) return(suppressWarnings(as.numeric(m$expiration_value[1]))) }; NA_real_ }
  ev <- unique(d$event); d$settled <- vapply(ev, value, 0)[match(d$event, ev)]
  d$profit <- ifelse(d$side == "", NA, as.numeric((d$settled > d$strike) == (d$side == "YES")) - d$cost)
  print(d[, c("event", "minutes_left", "center", "width", "settled", "side", "strike", "cost", "profit")], row.names = FALSE)
  z <- (d$settled - d$center) / d$width; t <- d$profit[!is.na(d$profit)]
  cat(sprintf("\nSettled within one width of the prediction: %.0f%% (about 75%% is normal).\n", 100 * mean(abs(z) < 1, na.rm = TRUE)))
  if (length(t)) cat(sprintf("Paper trades: %d. Average result after fees: %s per contract.\n", length(t), cents(mean(t))))
  if (length(t) < 300) cat("Far too few to judge: aim for hundreds of different hours.\n")
  quit(status = 0)
}

model_file <- file.path(dir, "model.rds"); if (!file.exists(model_file)) stop("run research/model/fit.R first")
model <- readRDS(model_file); now <- as.numeric(Sys.time())
if (now - model$fitted_to > 45 * 86400) cat("The model is over 45 days old: rerun update.R and fit.R.\n")
close <- ceiling(now / 3600) * 3600; last <- floor(now / 60) * 60 - 60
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
center <- spot; width <- spot * sqrt(var); left <- (close - as.numeric(Sys.time())) / 60
d <- decide(k$floor_strike, q(k$yes_bid_dollars, 0), q(k$yes_ask_dollars, 1), center, width)
kf <- fit_ladder(d$strike, d$bid, d$ask, nu = o$nu)

cat(sprintf("%s, %.0f minutes left. BTC is %s.\n", k$event_ticker[1], left, usd(spot)))
cat(sprintf("Prediction: %s, give or take %s.", usd(center), usd(width)))
cat(if (isTRUE(kf$ok)) sprintf("   Kalshi implies: %s, give or take %s.\n\n", usd(kf$mean), usd(kf$sd)) else "\n\n")
show <- d[order(abs(d$strike - center))[seq_len(min(10, nrow(d)))], ]; show <- rbind(show, d[d$buy & !d$strike %in% show$strike, ]); show <- show[order(show$strike), ]
print(data.frame(above = usd(show$strike + .01), chance = sprintf("%.0f%%", 100 * show$model_yes), kalshi_bid = cents(show$bid), kalshi_ask = cents(show$ask),
                 best_side = show$side, edge = cents(show$edge), decision = ifelse(show$buy, paste("BUY", show$side), "")), row.names = FALSE)
b <- d[d$buy, ]; none <- !nrow(b)
cat(if (none) "\nDecision: don't buy. No contract is worth its price.\n" else
  sprintf("\nDecision (paper only): buy %s on \"above %s\" at %s including the fee. The model gives it %.0f%%.\n", b$side, usd(b$strike + .01), cents(b$cost), 100 * b$p_win))
row <- data.frame(made = round(now), event = k$event_ticker[1], close, minutes_left = round(left, 1), spot = round(spot, 2), center = round(center, 2), width = round(width, 2),
                  kalshi_center = round(kf$mean, 2), kalshi_width = round(kf$sd, 2), side = if (none) "" else b$side, strike = if (none) NA else b$strike,
                  cost = if (none) NA else round(b$cost, 4), p_win = if (none) NA else round(b$p_win, 4))
write.table(row, log_file, append = file.exists(log_file), sep = ",", row.names = FALSE, col.names = !file.exists(log_file))
