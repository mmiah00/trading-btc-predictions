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

# Paper trading's rule: at most one contract per event and time. A minute late: decided on the quote then, bought at the quote a minute later if still worth it.
replay <- function(x) bind_rows(lapply(split(x, list(x$event, x$left), drop = TRUE), function(g) { r <- pick_trade(g, g$use[1]); r[r$buy, ] }))
cents <- function(x) { v <- by_event(x$profit, x$event) * 100; sprintf("%+.2f (%+.2f to %+.2f)", v[1], v[2], v[3]) }
rows <- list()
for (name in c("model alone", "trusted")) {
  t$use <- if (name == "trusted") t$w else 1; b <- replay(t)
  b$profit <- ifelse(b$side == "YES", b$won, 1 - b$won) - b$cost
  late <- ifelse(b$side == "YES", b$ask_next + fee(b$ask_next, o$contracts), 1 - b$bid_next + fee(b$bid_next, o$contracts))
  b$late <- ifelse(b$p_win - late > o$buffer, ifelse(b$side == "YES", b$won, 1 - b$won) - late, NA)
  for (h in c(30, 15)) { k <- b$left == h; l <- b[k & !is.na(b$late), ]; l$profit <- l$late
    rows[[length(rows) + 1]] <- tibble(using = name, left = h, trades = sum(k), of_events = n_distinct(t$event[t$left == h]), cents_after_fees = if (sum(k) >= 20) cents(b[k, ]) else "-",
                                       a_minute_late = if (nrow(l) >= 20) cents(l) else "-") } }
cat("\nPretend trades with paper trading's rule, cents per contract after fees, 95% interval over events:\n"); print(as.data.frame(bind_rows(rows)), row.names = FALSE)

w <- fit_trust(d$won, d$model_yes, d$bid, d$ask)
saveRDS(list(w = w, prices = nrow(d), events = n_distinct(d$event), from = months[1], to = months[length(months)], made = Sys.time()), file.path(dir, "trust.rds"))
cat(sprintf("\nw fitted on all %d months: %.2f. Saved to %s; rerun research/model/fit.R to put it in the model.\n", length(months), w, file.path(dir, "trust.rds")))
