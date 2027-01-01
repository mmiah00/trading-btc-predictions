# Who takes liquidity on KXBTCD, and who loses: every trade in the market test's sampled hours (February to October
# 2026), with the side the taker was on, scored at settlement. A taker who buys YES at p, or sells NO at 1 - p, is long
# YES at p; the resting order on the other side is short YES at p. Groups of takers that lose after costs are
# counterparties a resting order would want to meet. An exploration, not a registered test: a group worth trading is
# registered and confirmed once on November before anything uses it. The groups are fixed here, before any results.
source("research/spike/functions.R")

flow_settings <- list(
  from = "2026-02-01", to = "2026-11-01",                        # the market test's sampled events; November stays unseen
  price_bands = c(0, .10, .35, .65, .90, 1.0001),                # the price the taker paid for its side
  price_labels = c("under 10c", "10-35c", "35-65c", "65-90c", "90c or more"),
  size_bands = c(0, 10, 100, 1000, Inf), size_labels = c("1-9", "10-99", "100-999", "1,000 or more"),
  left_bands = c(0, 5, 15, 30, 45, 60, Inf), left_labels = c("under 5", "5-15", "15-30", "30-45", "45-60", "over 60"),   # minutes before settlement; markets open up to a day ahead
  jump = 3, jump_minutes = 5,                                    # "after a jump": a 3 sd 5-minute BTC move ended in the 5 minutes before
  draws = 1000
)

# One page of Kalshi's trades API as a table: time (seconds, UTC), contracts, YES price (dollars), whether the taker
# ended up long YES (bought YES or sold NO), and whether it was a block trade.
#   body: the response body
parse_trades <- function(body) {
  x <- jsonlite::fromJSON(body)$trades
  if (!NROW(x)) return(tibble(trade_id = character(), ticker = character(), time = numeric(), contracts = numeric(), yes_price = numeric(), taker_yes = logical(), block = logical()))
  side <- if (!is.null(x$taker_outcome_side)) x$taker_outcome_side else x$taker_side
  side[is.na(side) & !is.null(x$taker_side)] <- x$taker_side[is.na(side)]
  if (length(side) != nrow(x) || !all(side %in% c("yes", "no"))) stop("a trade without the taker's side")
  tibble(trade_id = x$trade_id, ticker = x$ticker, time = as.numeric(as.POSIXct(sub("Z$", "", x$created_time), format = "%Y-%m-%dT%H:%M:%OS", tz = "UTC")),
         contracts = as.numeric(x$count_fp), yes_price = as.numeric(x$yes_price_dollars), taker_yes = side == "yes",
         block = if (is.null(x$is_block_trade)) FALSE else as.logical(x$is_block_trade))
}

# Each trade held to settlement, per contract:
#   taker_price   what the taker paid for its side (the YES price, or 1 minus it for NO)
#   taker_won     1 if the taker's side settled in the money
#   taker_profit  taker_won - taker_price - Kalshi's taker fee for an order of this size
#   maker_profit  the resting order's: taker_price - taker_won (no maker fee on KXBTCD)
#   trades: from download.R (won, contracts, yes_price, taker_yes)
score_trades <- function(trades) {
  trades |> mutate(taker_price = ifelse(taker_yes, yes_price, 1 - yes_price), taker_won = ifelse(taker_yes, won, 1 - won),
                   taker_profit = taker_won - taker_price - fee(taker_price, contracts), maker_profit = taker_price - taker_won)
}

# The groups each trade falls in. session is New York time: US hours are 9:30 to 16:00 on weekdays.
#   moves: from spike_moves(), for the jump flag
flow_groups <- function(t, moves, o = flow_settings) {
  # the last whole minute before the trade: New York time, and the jump flag over the `jump_minutes` ending then
  last <- floor(t$time / 60) * 60; u <- unique(last); k <- match(last, u)
  ny <- as.POSIXlt(as.POSIXct(u, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")   # once per minute, not per trade
  hour <- (ny$hour + ny$min / 60)[k]; weekend <- (ny$wday %in% c(0, 6))[k]
  i <- match(last, moves$end)
  big <- is.finite(moves$move) & abs(moves$move) >= o$jump
  jumped <- Reduce(`|`, lapply(seq_len(o$jump_minutes) - 1, function(j) coalesce(big[rows_back(i, j)], FALSE)))
  t |> mutate(side = ifelse(taker_yes, "taker long YES", "taker long NO"),
              price_band = cut(taker_price, o$price_bands, o$price_labels, right = FALSE),
              size = cut(contracts, o$size_bands, o$size_labels, right = FALSE),
              left = cut((close - time) / 60, o$left_bands, o$left_labels, right = FALSE),
              session = ifelse(weekend, "weekend", ifelse(hour >= 9.5 & hour < 16, "weekday, US hours", ifelse(hour >= 16, "weekday, evening", "weekday, overnight"))),
              after_jump = ifelse(jumped, "after a jump", "no recent jump"),
              upside = strike > moves$price[i])
}

# Per contract, weighted by contracts, by group: the taker's profit after fees and the resting order's, with 95%
# intervals resampling whole UTC days (hours in a day share BTC's path), plus the taker's hit rate and break-even.
flow_summary <- function(t, by, o = flow_settings) {
  d <- t |> mutate(day = close %/% 86400) |> group_by(across(all_of(by)), day) |>
    summarise(n = n(), w = sum(contracts), tk = sum(taker_profit * contracts), mk = sum(maker_profit * contracts),
              won = sum(taker_won * contracts), paid = sum(taker_price * contracts), .groups = "drop")
  total <- sum(d$w)
  d |> group_by(across(all_of(by))) |> group_modify(function(x, key) {
    set.seed(1); b <- replicate(o$draws, { i <- sample.int(nrow(x), replace = TRUE); c(sum(x$tk[i]), sum(x$mk[i])) / sum(x$w[i]) })
    b <- matrix(b, nrow = 2)
    tibble(trades = sum(x$n), contracts = sum(x$w), share = sum(x$w) / total, days = nrow(x), hit_rate = sum(x$won) / sum(x$w), breakeven = sum(x$paid) / sum(x$w),
           taker = sum(x$tk) / sum(x$w), taker_low = quantile(b[1, ], .025), taker_high = quantile(b[1, ], .975),
           maker = sum(x$mk) / sum(x$w), maker_low = quantile(b[2, ], .025), maker_high = quantile(b[2, ], .975))
  }) |> ungroup()
}

# Registered test b_cheap_side_maker (research/registry/features.csv): resting orders filled where the taker paid at
# least 10 and under 35 cents for its side, from 30 to under 60 minutes before settlement, held to settlement.
cheap_side_settings <- list(low = 0.10, high = 0.35, left = c(30, 60), draws = 2000)
in_cheap_side <- function(t, o = cheap_side_settings) {
  left <- (t$close - t$time) / 60
  !t$block & t$taker_price >= o$low & t$taker_price < o$high & left >= o$left[1] & left < o$left[2]
}
# The slice's sums per UTC day, reading one file of trades at a time so tens of millions of trades fit in memory.
#   files: parquet files from download.R
cheap_side_days <- function(files, o = cheap_side_settings) {
  cols <- c("event", "close", "time", "contracts", "yes_price", "taker_yes", "won", "block")
  bind_rows(lapply(files, function(f) {
    t <- score_trades(arrow::read_parquet(f, col_select = all_of(cols)))
    t[in_cheap_side(t, o), ] |> mutate(day = close %/% 86400) |> group_by(day) |>
      summarise(events = n_distinct(event), trades = n(), profit = sum(maker_profit * contracts), contracts = sum(contracts), .groups = "drop")   # profit first: it needs each trade's size
  })) |> group_by(day) |> summarise(across(everything(), sum), .groups = "drop")
}
# Plateau checks (plan Decision 90), added on 2026-12-30 before stage 1 ran. They are reported beside the registered
# verdict and are not part of it, since the test was registered before the rule existed.
#   threshold neighbors: each limit of the slice moved 20% either way, one at a time; each must pass the same rule
#   event-disjoint groups: in calendar months and in 4-hour blocks of the settlement hour (both New York time), the
#   average is above zero in at least two-thirds of the groups and no group's interval lies entirely below zero; no
#   event falls in two groups of either split
cheap_side_neighbors <- function(o = cheap_side_settings) {
  n <- list(registered = o)
  for (k in c("low", "high")) for (f in c(.8, 1.2)) { x <- o; x[[k]] <- round(o[[k]] * f, 2); n[[sprintf("%s %.0f cents", if (k == "low") "from" else "under", 100 * x[[k]])]] <- x }
  for (j in 1:2) for (f in c(.8, 1.2)) { x <- o; x$left[j] <- o$left[j] * f; n[[sprintf("%s %g minutes", if (j == 1) "from" else "under", x$left[j])]] <- x }
  n
}
# Sums per UTC day for every neighbor, and for the registered slice per day within each month and each hour block,
# reading one file at a time.
cheap_side_plateau_days <- function(files, o = cheap_side_settings) {
  nb <- cheap_side_neighbors(o)
  lo <- min(sapply(nb, `[[`, "low")); hi <- max(sapply(nb, `[[`, "high"))
  l1 <- min(sapply(nb, function(x) x$left[1])); l2 <- max(sapply(nb, function(x) x$left[2]))
  cols <- c("event", "close", "time", "contracts", "yes_price", "taker_yes", "won", "block")
  sums <- function(x, ...) x |> group_by(...) |>
    summarise(events = n_distinct(event), trades = n(), profit = sum(maker_profit * contracts), contracts = sum(contracts), .groups = "drop")
  parts <- lapply(files, function(f) {
    t <- score_trades(arrow::read_parquet(f, col_select = all_of(cols)))
    left <- (t$close - t$time) / 60
    t <- t[!t$block & t$taker_price >= lo & t$taker_price < hi & left >= l1 & left < l2, ] |> mutate(day = close %/% 86400)
    u <- unique(t$close); ny <- as.POSIXlt(as.POSIXct(u, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")
    t$month <- format(ny[match(t$close, u)], "%Y-%m")   # New York dates, as Kalshi names the events
    t$hours <- sprintf("%02d-%02d", 4 * (ny$hour[match(t$close, u)] %/% 4), 4 * (ny$hour[match(t$close, u)] %/% 4) + 4)
    reg <- t[in_cheap_side(t, o), ]
    list(neighbors = bind_rows(lapply(names(nb), function(k) sums(t[in_cheap_side(t, nb[[k]]), ], day) |> mutate(variant = k))),
         months = sums(reg, month, day), hours = sums(reg, hours, day))
  })
  add_up <- function(x, ...) bind_rows(x) |> group_by(...) |> summarise(across(c(events, trades, profit, contracts), sum), .groups = "drop")
  list(neighbors = add_up(lapply(parts, `[[`, "neighbors"), variant, day), months = add_up(lapply(parts, `[[`, "months"), month, day),
       hours = add_up(lapply(parts, `[[`, "hours"), hours, day))
}
# Each group's average with its day-resampled interval, through cheap_side_verdict.
#   d: sums per day with a column `by` naming the group
cheap_side_groups <- function(d, by, o = cheap_side_settings)
  bind_rows(lapply(split(d, d[[by]]), function(x) as_tibble(cheap_side_verdict(x, o)) |> mutate(group = x[[by]][1])))
# The verdicts: every neighbor through cheap_side_verdict, and each group's average with its day-resampled interval.
cheap_side_plateau <- function(p, o = cheap_side_settings) {
  spread_out <- function(g) mean(g$estimate > 0) >= 2 / 3 && all(g$high > 0)
  nb <- cheap_side_neighbors(o)
  neighbors <- cheap_side_groups(p$neighbors, "variant", o) |> mutate(group = factor(group, names(nb))) |> arrange(group)
  months <- cheap_side_groups(p$months, "month", o); hours <- cheap_side_groups(p$hours, "hours", o)
  list(neighbors = neighbors, months = months, hours = hours,
       holds = all(neighbors$pass) && spread_out(months) && spread_out(hours))
}

# The pass rule: the contract-weighted average above 0, with a 95% interval resampling whole UTC days above 0.
cheap_side_verdict <- function(days, o = cheap_side_settings) {
  set.seed(1); b <- replicate(o$draws, { i <- sample.int(nrow(days), replace = TRUE); sum(days$profit[i]) / sum(days$contracts[i]) })
  est <- sum(days$profit) / sum(days$contracts); low <- unname(quantile(b, .025)); high <- unname(quantile(b, .975))
  list(estimate = est, low = low, high = high, p = mean(b <= 0), pass = est > 0 && low > 0, days = nrow(days), events = sum(days$events),
       trades = sum(days$trades), contracts = sum(days$contracts))
}
