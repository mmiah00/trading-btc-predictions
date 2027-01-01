#!/usr/bin/env Rscript
# Downloads every trade in KXBTCD events from Kalshi's historical trades API, with the side the taker was on, for every
# market in the event that traded. Safe to stop and rerun.
#   Rscript research/flow/download.R [folder]            the market test's sampled events, February to October 2026, into
#                                                        kalshi_trades (the flow study; about three and a half hours)
#   Rscript research/flow/download.R [folder] --stage1   every other event settling in those months, into
#                                                        kalshi_trades_stage1 (b_cheap_side_maker's stage 1; about ten hours)
#   Rscript research/flow/download.R [folder] --november every event settling in November 2026, the confirmation stretch,
#                                                        into kalshi_trades_november (b_cheap_side_maker's stage 2; about two
#                                                        hours). Downloading reads no result; cheap_side.R november is the use
# Markets settled after Kalshi's historical cutoff (GET historical/cutoff) are on the live endpoints instead, and a
# market whose trades could straddle the cutoff is read from both and merged.
# Needs the settlements (research/history/update.R), and for the first two the market test's candles (research/market_test/download.R).
source("research/history/sources.R"); source("research/flow/functions.R")
args <- commandArgs(trailingOnly = TRUE); stage1 <- "--stage1" %in% args; november <- "--november" %in% args
args <- setdiff(args, c("--stage1", "--november")); if (stage1 && november) stop("choose --stage1 or --november")
dir <- if (length(args)) args[1] else file.path("data", "history")
o <- flow_settings; rate <- if (stage1 || november) 12 else 10
out <- file.path(dir, if (stage1) "kalshi_trades_stage1" else if (november) "kalshi_trades_november" else "kalshi_trades")
dir.create(out, showWarnings = FALSE)
settled <- function(from, to) load_settlements(dir) |> filter(startsWith(event, "KXBTCD-"), close %% 3600 == 0, close > day_ts(from), close <= day_ts(to)) |>
  distinct(event, close)
if (november) events <- settled("2026-11-01", "2026-12-01") else {
  files <- list.files(file.path(dir, "kalshi_candles"), "\\.parquet$", full.names = TRUE)
  if (!length(files)) stop("no market test candles: run research/market_test/download.R first")
  sample <- bind_rows(lapply(files, function(f) arrow::read_parquet(f, col_select = c("event", "close")))) |> distinct() |>
    filter(close > day_ts(o$from), close <= day_ts(o$to))
  events <- if (!stage1) sample else settled(o$from, o$to) |> anti_join(sample, by = "event")
}
events <- events |> arrange(close, event)
# Kalshi's historical cutoff: markets settled before `markets`, and trades made before `trades`, are on the historical
# endpoints. February to October is long past it.
cutoff <- function() {
  if (!november) return(c(markets = Inf, trades = Inf))
  x <- jsonlite::fromJSON(fetch(paste0(kalshi_url, "historical/cutoff"), 1, function(b) grepl('"trades_created_ts"', b, fixed = TRUE)))
  at <- function(t) as.numeric(as.POSIXct(t, format = "%Y-%m-%dT%H:%M:%OSZ", tz = "UTC"))
  c(markets = at(x$market_settled_ts), trades = at(x$trades_created_ts))
}
cat(sprintf("%d events to download\n", nrow(events)))
groups <- split(events, ceiling(seq_len(nrow(events)) / 20))
for (g in seq_along(groups)) {
  file <- file.path(out, sprintf("group_%03d.parquet", g))
  if (file.exists(file)) next
  e <- groups[[g]]; cut <- cutoff()
  lists <- fetch(paste0(kalshi_url, ifelse(e$close > cut[["markets"]], "markets", "historical/markets"), "?limit=1000&event_ticker=", e$event), rate,
                 function(b) grepl('"markets"', b), steady = TRUE)
  markets <- bind_rows(lapply(seq_len(nrow(e)), function(i) {
    m <- jsonlite::fromJSON(lists[i])$markets
    if (!NROW(m)) if (november) stop("Kalshi listed no markets for ", e$event[i]) else return(NULL)
    m <- m[as.numeric(m$volume_fp) > 0 & m$result %in% c("yes", "no"), ]
    tibble(event = e$event[i], close = e$close[i], ticker = m$ticker, strike = m$floor_strike, won = as.numeric(m$result == "yes"),
           volume = as.numeric(m$volume_fp))
  }))
  # Markets open up to a day early, so one closing within two days after the trades cutoff may have trades on both sides of it.
  pages <- list()
  todo <- bind_rows(tibble(ticker = markets$ticker, path = "historical/trades")[markets$close - 2 * 86400 < cut[["trades"]], ],
                    tibble(ticker = markets$ticker, path = "markets/trades")[markets$close > cut[["trades"]], ]) |> mutate(cursor = "")
  for (page in 1:500) {
    if (!nrow(todo)) break
    urls <- sprintf("%s%s?limit=1000&ticker=%s%s", kalshi_url, todo$path, todo$ticker,
                    ifelse(todo$cursor == "", "", paste0("&cursor=", vapply(todo$cursor, URLencode, "", reserved = TRUE))))
    bodies <- fetch(urls, rate, function(b) grepl('"trades"', b), steady = TRUE)
    pages <- c(pages, lapply(bodies, parse_trades))
    cursors <- vapply(bodies, function(b) { k <- jsonlite::fromJSON(b)$cursor; if (is.null(k)) "" else k }, "", USE.NAMES = FALSE)
    todo <- tibble(ticker = todo$ticker, path = todo$path, cursor = cursors) |> filter(cursor != "")
  }
  if (nrow(todo)) stop("more than 500 pages of trades for ", todo$ticker[1])
  d <- bind_rows(pages) |> distinct(trade_id, .keep_all = TRUE) |> inner_join(markets |> select(-volume), by = "ticker") |> arrange(close, ticker, time)
  arrow::write_parquet(d, paste0(file, ".tmp")); file.rename(paste0(file, ".tmp"), file)
  cat(sprintf("%s group %d of %d: %d events, %d markets, %s trades, contracts %.1f%% of the markets' volume\n", format(Sys.time(), "%H:%M:%S"), g,
              length(groups), n_distinct(markets$event), nrow(markets), format(nrow(d), big.mark = ","), 100 * sum(d$contracts) / sum(markets$volume)))
}
cat("up to date\n")
