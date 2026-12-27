# Past order flow from Coinbase's public trade history, for testing direction signals.
# Fixed before downloading: 3,000 random hours, one forecast 15 minutes before each settlement.
flow_settings <- list(hours = 3000, seed = 1, from = "2024-01-01", to = "2026-11-01", left = 15, minutes = 5, large = 1, per_sec = 6)
trades_url <- function(after, limit = 1000) sprintf("https://api.exchange.coinbase.com/products/BTC-USD/trades?limit=%d&after=%.0f", limit, after)
trades_ok <- function(b) startsWith(b, "[{")
# Coinbase reports the side of the resting order, so a trade marked "sell" was started by a buyer.
parse_trades <- function(b) {
  x <- jsonlite::fromJSON(b)
  data.frame(id = as.numeric(x$trade_id), t = as.numeric(as.POSIXct(x$time, format = "%Y-%m-%dT%H:%M:%OS", tz = "UTC")),
             buy = x$side == "sell", size = as.numeric(x$size), price = as.numeric(x$price))
}

# All trades in the `seconds` before each target time. Trades can only be looked up by number, so this searches
# for the right place, using known (id, time) pairs in `map`. `get` downloads pages for a vector of `after` ids.
trades_before <- function(targets, seconds, map, get) {
  n <- length(targets); pages <- vector("list", n); map <- map[order(map$t), ]
  k <- findInterval(targets, map$t); stopifnot(k > 0, k < nrow(map))
  lo <- map$id[k]; tlo <- map$t[k]; hi <- map$id[k + 1]; thi <- map$t[k + 1]
  guess <- lo + (hi - lo) * (targets - tlo) / (thi - tlo) + 500; stage <- rep("search", n)
  for (round in 1:60) {
    a <- which(stage != "done"); if (!length(a)) break
    got <- get(round(guess[a]))
    for (j in seq_along(a)) {
      i <- a[j]; p <- got[[j]]; p <- p[order(p$id), ]; first <- p$t[1]; last <- p$t[nrow(p)]; end <- p$id[nrow(p)]
      if (stage[i] == "search") {
        if (last < targets[i]) {
          lo[i] <- end; tlo[i] <- last
        } else if (first > targets[i]) {
          hi[i] <- p$id[1]; thi[i] <- first
        } else stage[i] <- "collect"
        if (stage[i] == "search") {
          # Step by the local trading pace, but halve the range now and then so it always finishes.
          pace <- nrow(p) / max(last - first, 0.5)
          g <- if (last < targets[i]) end + (targets[i] - last) * pace + 500 else p$id[1] - (first - targets[i]) * pace + 500
          if (round %% 3 == 0 || g <= lo[i] || g > hi[i] + 1000) g <- (lo[i] + hi[i]) / 2 + 500
          guess[i] <- max(g, lo[i] + 2)
        }
      }
      if (stage[i] == "collect") {
        pages[[i]] <- rbind(p, pages[[i]])
        if (first < targets[i] - seconds) stage[i] <- "done" else guess[i] <- p$id[1]
      }
    }
  }
  if (any(stage != "done")) stop("could not find trades for some times")
  lapply(seq_len(n), function(i) { p <- pages[[i]]; p <- p[!duplicated(p$id), ]; p[p$t >= targets[i] - seconds & p$t < targets[i], ] })
}

# Trades to one row per minute before the target (ago = 1 is the last minute).
flow_minutes <- function(p, target, minutes, large = flow_settings$large) {
  ago <- factor(floor((target - p$t) / 60 - 1e-9) + 1, levels = seq_len(minutes)); s <- function(k) as.numeric(xtabs(size ~ ago, data.frame(size = p$size * k, ago)))
  data.frame(ago = seq_len(minutes), bought = s(p$buy), sold = s(!p$buy), big_bought = s(p$buy & p$size >= large), big_sold = s(!p$buy & p$size >= large), trades = as.numeric(table(ago)))
}

# The four inputs. usual = the average volume of a 5-minute stretch over the past day.
flow_inputs <- function(f, usual) {
  one <- f[f$ago == 1, ]; all <- aggregate(cbind(bought, sold, big_bought, big_sold) ~ close, f, sum)
  one <- one[match(all$close, one$close), ]; u <- usual[match(all$close, names(usual))]
  share <- function(a, b) ifelse(a + b > 0, (a - b) / (a + b), 0); cap <- function(x) pmin(pmax(x, -5), 5)
  data.frame(close = all$close, balance_1 = share(one$bought, one$sold), balance_5 = share(all$bought, all$sold),
             net_5 = cap((all$bought - all$sold) / u), large_5 = cap((all$big_bought - all$big_sold) / u))
}
sample_hours <- function(closes, o = flow_settings) {
  day <- function(x) as.numeric(as.POSIXct(x, tz = "UTC")); closes <- sort(unique(closes[closes > day(o$from) & closes <= day(o$to)]))
  set.seed(o$seed); closes[sample.int(length(closes), min(o$hours, length(closes)))]
}
