#!/usr/bin/env Rscript
# How much to trust the model against Kalshi's prices (Decision 50): p = Kalshi's mid + w * (model - mid).
# One w for every strike and time (Decision 51), fitted on the Kalshi comparison with the weekend correction.
# Near-the-money strikes are left out, since they are not traded (Decision 4).
#   Rscript research/market_test/report.R --corrected    first, to make market_test_corrected.rds
#   Rscript research/model/trust.R [folder]
source("research/model/functions.R"); source("research/market_test/functions.R"); o <- model_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
file <- file.path(dir, "market_test_corrected.rds"); if (!file.exists(file)) stop("run research/market_test/report.R --corrected first")
d <- readRDS(file) |> filter(left %in% c(30, 15), tradeable(z)) |> rename(model_yes = p_model)
d$month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m")
months <- sort(unique(d$month)); first <- test_settings$train_months
ci <- function(x, event) { v <- by_event(x, event); sprintf("%+.4f (%+.4f to %+.4f)", v[1], v[2], v[3]) }
cat(sprintf("%d strike prices in %d events, %s to %s, 30 and 15 minutes before settlement, at least %.1f Kalshi widths from its center.\n",
            nrow(d), n_distinct(d$event), months[1], months[length(months)], o$near))

# Each month's w is fitted on earlier months only.
d$w <- NA_real_
for (m in months[-seq_len(first)]) { tr <- d$month < m; d$w[d$month == m] <- fit_trust(d$won[tr], d$model_yes[tr], d$bid[tr], d$ask[tr]) }
t <- d[!is.na(d$w), ]; mid <- (coalesce(t$bid, 0) + coalesce(t$ask, 1)) / 2
cat("\nw by month, each fitted on the months before it:\n"); print(t |> distinct(month, w) |> mutate(w = round(w, 2)) |> as.data.frame(), row.names = FALSE)
L <- function(p) log_loss(p, t$won)
cat("\nLog loss against Kalshi's mid, on months not used for fitting. Below 0 beats Kalshi.\n")
print(bind_rows(lapply(c(30, 15), function(h) { k <- t$left == h
  tibble(left = h, prices = sum(k), model_alone = ci((L(t$model_yes) - L(mid))[k], t$event[k]), trusted = ci((L(mid + t$w * (t$model_yes - mid)) - L(mid))[k], t$event[k])) })) |> as.data.frame(), row.names = FALSE)

# Paper trading's rule: at most one strike per event and time, sized for the account (Section 12), with the fee for that
# many contracts. A minute late: decided on the quote then, bought at the quote a minute later if still worth it.
replay <- function(x) bind_rows(lapply(split(x, list(x$event, x$left), drop = TRUE), function(g) { r <- pick_trade(g, g$use[1]); r[r$buy, ] }))
cents <- function(x, event) { v <- by_event(x, event) * 100; sprintf("%+.2f (%+.2f to %+.2f)", v[1], v[2], v[3]) }
dollars <- function(x, event) { v <- by_event(x, event); sprintf("%+.3f (%+.3f to %+.3f)", v[1], v[2], v[3]) }
rows <- list(); days <- list()
for (name in c("model alone", "trusted")) {
  t$use <- if (name == "trusted") t$w else 1; b <- replay(t); won <- ifelse(b$side == "YES", b$won, 1 - b$won)
  b$profit <- won - b$cost; b$usd <- b$profit * b$contracts
  price <- ifelse(b$side == "YES", b$ask_next, 1 - b$bid_next); late <- price + fee(price, b$contracts)
  b$late <- ifelse(b$p_win - late > o$buffer, won - late, NA)
  for (h in c(30, 15)) { k <- b$left == h; x <- b[k, ]; l <- x[!is.na(x$late), ]
    rows[[length(rows) + 1]] <- tibble(using = name, left = h, trades = nrow(x), of_events = n_distinct(t$event[t$left == h]),
      contracts = sum(x$contracts), cents_per_contract = if (nrow(x) >= 20) cents(rep(x$profit, x$contracts), rep(x$event, x$contracts)) else "-",
      dollars_per_trade = if (nrow(x) >= 20) dollars(x$usd, x$event) else "-", total = sprintf("%+.2f", sum(x$usd)),
      a_minute_late = if (nrow(l) >= 20) cents(rep(l$late, l$contracts), rep(l$event, l$contracts)) else "-")
    day <- tapply(x$usd, format(as.POSIXct(x$close - 1, origin = "1970-01-01", tz = "America/New_York"), "%Y-%m-%d"), sum)
    days[[length(days) + 1]] <- tibble(using = name, left = h, days_traded = length(day), losing_days = sprintf("%.0f%%", 100 * mean(day < 0)),
      worst_day = sprintf("%+.2f", min(day)), best_day = sprintf("%+.2f", max(day))) } }
cat(sprintf("\nPretend trades with paper trading's rule for a $%.0f account: %s, at most $%.2f on one event.\n", o$bankroll,
            if (is.null(o$fixed)) "a quarter of the Kelly stake" else sprintf("%d contract%s per trade", o$fixed, if (o$fixed == 1) "" else "s"), o$bankroll * o$event_cap))
cat("Cents per contract and dollars per trade are after fees, with 95% intervals over events. Total is in dollars.\n")
print(as.data.frame(bind_rows(rows)), row.names = FALSE)
cat("\nBy day (US Eastern), in dollars, on days with a trade:\n"); print(as.data.frame(bind_rows(days)), row.names = FALSE)

w <- fit_trust(d$won, d$model_yes, d$bid, d$ask)
saveRDS(list(w = w, prices = nrow(d), events = n_distinct(d$event), from = months[1], to = months[length(months)], made = Sys.time()), file.path(dir, "trust.rds"))
cat(sprintf("\nw fitted on all %d months: %.2f. Saved to %s; rerun research/model/fit.R to put it in the model.\n", length(months), w, file.path(dir, "trust.rds")))
