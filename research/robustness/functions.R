# Day-block bootstrap for loss limits (plan Decision 91).
# Applied first to E9-M's stops. Decision 80 registered two that each end the live test as a fail: $3 of realized loss in
# one New York day, or $10 in total. Decision 93 (the owner's choice, after this bootstrap) makes the $3 one a pause until
# the next New York day; only the $10 one fails the test. The question is how often they fire by chance when E9-M works
# about as tested.
suppressPackageStartupMessages({ library(dplyr) })

stop_settings <- list(
  min_ask = .03, max_ask = .20,   # E9-M quotes YES asks of 3 to 20 cents on upside strikes
  left = 30,                      # the longshot table's snapshot 30 minutes before settlement (E9-M quotes 60 to 10)
  day_stop = 3, total_stop = 10,  # dollars of realized loss (Decisions 80 and 93)
  day_pause = TRUE,               # the day stop pauses until the next New York day (Decision 93); FALSE: it fails the test
  days = 56, fills = 300,         # the live test ends at 300 events with a fill or 8 weeks
  draws = 4000)

# Release times (UTC seconds) from research/calendar/releases.csv, without cancelled ones.
release_times <- function(path = "research/calendar/releases.csv") {
  r <- read.csv(path, stringsAsFactors = FALSE)
  r <- r[r$status != "cancelled", ]
  as.numeric(as.POSIXct(paste(r$date, r$time_et), format = "%Y-%m-%d %H:%M", tz = "America/New_York"))
}

# One candidate sale per event: the YES ask E9-M would join, held to settlement, from the longshot table
# (data/history/longshot_trades.rds). E9-M picks the strike with the largest ask - p1; without p1 here, `pick` brackets it:
#   "nearest": the qualifying strike with the highest ask (nearest the money, the largest chance of a loss)
#   "random":  any qualifying strike
#   "farthest": the cheapest qualifying strike
# Hours with a scheduled release are left out, as E9-M doesn't quote them. Profit per contract: ask - won (no maker fee).
e9m_candidates <- function(x, releases, o = stop_settings, pick = "random", seed = 1) {
  x <- x[x$left == o$left & x$ask >= o$min_ask & x$ask <= o$max_ask, ]
  rel <- sort(releases)
  # a release at or after close - 3600 and before close (as the engine's Schedule::release_hour)
  in_release <- function(close) { j <- findInterval(close - 3600.5, rel) + 1; j <= length(rel) & rel[pmin(j, length(rel))] < close }
  x <- x[!in_release(x$close), ]
  set.seed(seed)
  x <- x |> group_by(event) |>
    slice(switch(pick, nearest = which.max(ask), farthest = which.min(ask), random = sample.int(n(), 1))) |> ungroup()
  ny <- as.POSIXlt(as.POSIXct(x$close, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")
  x |> transmute(event, close, nyday = format(ny, "%Y-%m-%d"), ask, won, profit = ask - won) |> arrange(close)
}

# How strongly fills lean toward events YES won, so that the average profit per fill is `shift` lower than for a sale at
# every event (adverse selection). With tilt a, a won event is filled 1 + a times as often as a lost one.
tilt_for <- function(c, shift) {
  p <- mean(c$won); q <- p + shift
  if (shift <= 0) return(0)
  q * (1 - p) / (p * (1 - q)) - 1
}
# Which events fill: each with chance `rate` on average, leaning toward won events by `tilt`.
fills <- function(won, rate, tilt) {
  w <- ifelse(won == 1, 1 + tilt, 1)
  runif(length(won)) < pmin(1, rate * w * length(won) / sum(w))
}

# One live test over candidates in time order (profit, won, and the index of their New York day). Fills are drawn and
# each stop is checked as results come in, hour by hour: the day's realized P&L reaching -day_stop, the running total
# reaching -total_stop. With o$day_pause, the hours left in a day after its stop are not quoted, so they have no fills.
# The test stops at `o$fills` fills. day_stop says whether any day reached its stop and paused counts those days;
# fail is the total stop, plus the day stop when it isn't a pause. low_day and low_total are the worst points reached.
run_test <- function(profit, won, day, rate, tilt, o = stop_settings) {
  k <- fills(won, rate, tilt); p <- profit[k]; d <- day[k]
  if (isTRUE(o$day_pause) && length(p)) {
    hit <- as.numeric(ave(p, d, FUN = cumsum) <= -o$day_stop)
    keep <- ave(hit, d, FUN = function(h) cumsum(h) - h) == 0      # up to and including the day's first stop
    p <- p[keep]; d <- d[keep]
  }
  if (length(p) > o$fills) { p <- p[seq_len(o$fills)]; d <- d[seq_len(o$fills)] }
  if (!length(p)) return(c(day_stop = 0, paused = 0, total_stop = 0, fail = 0, fills = 0, profit = 0, days = 0, low_day = 0, low_total = 0))
  run <- cumsum(p); in_day <- ave(p, d, FUN = cumsum)
  day_stop <- any(in_day <= -o$day_stop); total_stop <- any(run <= -o$total_stop)
  c(day_stop = day_stop, paused = if (isTRUE(o$day_pause)) length(unique(d[in_day <= -o$day_stop])) else 0,
    total_stop = total_stop, fail = total_stop || (day_stop && !isTRUE(o$day_pause)), fills = length(p), profit = sum(p),
    days = max(d), low_day = min(in_day, 0), low_total = min(run, 0))
}

# Many live tests of `o$days` New York days. blocks = "days" resamples whole days, keeping each day's hours together;
# "events" fills days of the same sizes with events drawn one by one, as if every hour were independent.
simulate_tests <- function(c, rate, tilt, blocks = "days", o = stop_settings, seed = 1) {
  rows <- split(seq_len(nrow(c)), c$nyday); sizes <- lengths(rows)
  set.seed(seed)
  res <- replicate(o$draws, {
    k <- sample.int(length(rows), o$days, replace = TRUE)
    i <- if (blocks == "days") unlist(rows[k], use.names = FALSE) else sample.int(nrow(c), sum(sizes[k]), replace = TRUE)
    run_test(c$profit[i], c$won[i], rep(seq_along(k), sizes[k]), rate, tilt, o)
  })
  as_tibble(t(res))
}

# ---- E10-M (b_favorite_maker, registered 2027-01-01): resting bids on the favorite, the other side of b_cheap_side_maker's slice ----
# Needs research/flow/functions.R (score_trades, in_cheap_side, cheap_side_settings, cheap_side_verdict).
e10m_settings <- modifyList(stop_settings, list(
  skip_hours = 8:11,             # New York settlement hours left out: events settling 8 a.m. to noon
  min_ask = NULL, max_ask = NULL, left = NULL))

# Every trade in b_cheap_side_maker's slice, reading one file at a time: the taker paid 10 to under 35 cents for the
# cheap side 30 to 60 minutes before settlement, so the resting order holds the favorite at 1 - taker_price.
#   files: parquet files from research/flow/download.R
cheap_side_slice <- function(files, o = cheap_side_settings) bind_rows(lapply(files, function(f) {
  t <- score_trades(arrow::read_parquet(f, col_select = c("event", "ticker", "close", "time", "contracts", "yes_price", "taker_yes", "won", "block")))
  t[in_cheap_side(t, o), c("event", "ticker", "close", "time", "contracts", "taker_yes", "taker_price", "taker_won", "maker_profit")]
}))

# The settlement hour in New York time (0 to 23) and the New York day of each close.
ny_close <- function(close) {
  u <- unique(close); ny <- as.POSIXlt(as.POSIXct(u, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York"); k <- match(close, u)
  list(hour = ny$hour[k], day = format(ny, "%Y-%m-%d")[k])
}

# Hours with a scheduled release (as the engine's Schedule::release_hour): a release at or after close - 3600, before close.
in_release_hour <- function(close, releases) {
  rel <- sort(releases); if (!length(rel)) return(rep(FALSE, length(close)))
  j <- findInterval(close - 3600.5, rel) + 1
  j <= length(rel) & rel[pmin(j, length(rel))] < close
}

# One candidate fill per event for the stop bootstrap, outside release hours and `skip_hours`, taken as E10-M's one
# contract and held to settlement. `pick` says which, none of them looking ahead within the window:
#   "strike":   a strike's cheap side chosen at random among those that traded in the slice, filled at its first trade
#               there (E10-M rests on one strike and keeps the first contract it gets)
#   "earliest": the event's earliest trade in the slice, on whichever strike
# Picking the dearest or cheapest favorite over the whole window would look ahead: a price's extreme is known only later.
# price is the cheap side's price, won whether the cheap side won (the favorite lost); profit per contract = price - won.
e10m_candidates <- function(s, releases, o = e10m_settings, pick = "strike", seed = 1) {
  s <- s[!in_release_hour(s$close, releases) & !ny_close(s$close)$hour %in% o$skip_hours, ]
  set.seed(seed)
  s <- if (pick == "earliest") s |> group_by(event) |> slice(which.min(time)) |> ungroup() else
    s |> group_by(event, ticker, taker_yes) |> slice(which.min(time)) |> group_by(event) |> slice(sample.int(n(), 1)) |> ungroup()
  s |> transmute(event, close, nyday = ny_close(close)$day, price = taker_price, won = taker_won, profit = taker_price - taker_won) |> arrange(close)
}
