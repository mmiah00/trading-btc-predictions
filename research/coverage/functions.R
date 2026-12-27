# Coverage of recorded data, hour by hour: what is missing, and which hours are complete enough to use.
source("research/load.R")
suppressMessages(library(dplyr))

# An hour is "complete" when all of these hold (Phase 0 exit gate, Section 14 of the plan). Fixed before looking at results.
coverage_rules <- list(
  index_seconds = 3590,    # of 3,600 one-second index values, and all 60 that the settlement averages
  index_quiet = 5,         # longest silence on either index channel, seconds
  kalshi_quiet = 30,       # on Kalshi's ticker, which shares the order books' connection
  exchange_quiet = 60,     # on Coinbase's and Bitstamp's best quotes (the fallback center); "all venues" adds the other five
  clock_ms = 1             # largest clock offset reported by chrony
)
venues <- c("coinbase", "bitstamp", "kraken", "gemini", "cryptocom", "bullish", "lmax")
secs <- function(ns) suppressWarnings(as.numeric(bit64::as.integer64(ns))) / 1e9   # rounds below a microsecond, as expected

# Longest silence inside each hour, in seconds, from receive times in seconds. A silence spanning hours counts in each
# hour for the part inside it. Hours in `hours` (start times) with no data at all get 3,600.
hour_quiet <- function(t, hours) {
  from <- min(hours); to <- max(hours) + 3600
  t <- sort(t[t >= from & t < to]); a <- c(from, t); b <- c(t, to)
  h0 <- floor(a / 3600); h1 <- floor((b - 1e-9) / 3600); n <- pmax(h1 - h0 + 1, 1)
  i <- rep(seq_along(a), n); h <- h0[i] + sequence(n) - 1
  len <- pmin(b[i], (h + 1) * 3600) - pmax(a[i], h * 3600)
  q <- tapply(len, h, max)
  out <- as.vector(q)[match(hours / 3600, as.numeric(names(q)))]; out[is.na(out)] <- 0; pmin(out, 3600)
}

# Receive times in seconds for one table (and one exchange) on one UTC date.
recv_seconds <- function(table, date, exchange = NULL, dir = file.path("data", "parquet")) {
  x <- open_data(table, dir) |> filter(date == !!date)
  if (!is.null(exchange)) x <- x |> filter(exchange == !!exchange)
  secs(collect(select(x, recv_ns))$recv_ns)
}

# One row per recorded hour, named by its settlement time (the end of the hour), from the converted Parquet files.
coverage_hours <- function(dir = file.path("data", "parquet")) {
  dates <- sort(unique(collect(distinct(open_data("kalshi_index", dir), date))$date))
  ev <- collect(open_data("recorder_event", dir)) |> mutate(t = secs(recv_ns))
  started <- min(ev$t[ev$kind == "start"], na.rm = TRUE)
  bind_rows(lapply(dates, function(day) {
    hours <- as.numeric(as.POSIXct(day, tz = "UTC")) + 3600 * 0:23
    hours <- hours[hours + 3600 > started & hours < max(ev$t)]
    if (!length(hours)) return(NULL)
    ix <- collect(select(filter(open_data("kalshi_index", dir), date == !!day), recv_ns, source_ts_ms))
    sec <- unique(floor(as.numeric(ix$source_ts_ms) / 1000))
    out <- tibble(close = hours + 3600, date = day,
                  index_seconds = as.integer(tabulate(match(floor(sec / 3600) * 3600, hours), length(hours))),
                  settle_prints = vapply(hours + 3600, function(T) sum(sec >= T - 60 & sec <= T - 1), 0L),
                  index_quiet = pmax(hour_quiet(secs(ix$recv_ns), hours),
                                     hour_quiet(recv_seconds("kalshi_index_5hz", day, dir = dir), hours)),
                  kalshi_quiet = hour_quiet(recv_seconds("kalshi_ticker", day, dir = dir), hours))
    for (v in venues) out[[paste0(v, "_quiet")]] <- hour_quiet(recv_seconds("quote", day, v, dir), hours)
    e <- ev[ev$t >= min(hours) & ev$t < max(hours) + 3600, ]; at <- match(floor(e$t / 3600) * 3600, hours)
    clock <- abs(suppressWarnings(as.numeric(vapply(strsplit(e$detail[e$kind == "clock"], ","), `[`, "", 5)))) * 1000
    out$restarts <- tabulate(at[e$kind == "start"], length(hours))
    out$disconnects <- tabulate(at[e$kind == "disconnect"], length(hours))
    out$rest_errors <- tabulate(at[e$kind == "rest_error"], length(hours))
    out$clock_ms <- vapply(seq_along(hours), function(k) max(c(0, clock[at[e$kind == "clock"] == k]), na.rm = TRUE), 0)
    out
  }))
}

# Kalshi's weekly pause, Thursday 3:00 to 5:00 a.m. New York time: hours touching it are expected to be incomplete.
maintenance <- function(close) {
  p <- as.POSIXlt(as.POSIXct(close - 3600, origin = "1970-01-01", tz = "UTC"), tz = "America/New_York")
  p$wday == 4 & p$hour >= 3 & p$hour < 5     # the hours starting 3 and 4 a.m. ET
}

judge <- function(x, o = coverage_rules) {
  core <- x$index_seconds >= o$index_seconds & x$settle_prints == 60 & x$index_quiet <= o$index_quiet &
    x$kalshi_quiet <= o$kalshi_quiet & x$coinbase_quiet <= o$exchange_quiet & x$bitstamp_quiet <= o$exchange_quiet &
    x$clock_ms <= o$clock_ms                  # a quick recorder restart is caught by the silences, if it lost anything
  others <- Reduce(`&`, lapply(setdiff(venues, c("coinbase", "bitstamp")), function(v) x[[paste0(v, "_quiet")]] <= o$exchange_quiet))
  x |> mutate(complete = core, all_venues = core & others, maintenance = maintenance(close))
}

# The longest run of consecutive complete hours. Maintenance hours neither break a run nor count toward it.
longest_run <- function(x) {
  x <- x[order(x$close), ]; x <- x[!x$maintenance, ]
  if (!any(x$complete)) return(list(hours = 0, from = NA, to = NA))
  joined <- c(FALSE, diff(x$close) == 3600 | maintenance_gap(x$close))
  start <- x$complete & !(joined & c(FALSE, head(x$complete, -1)))
  id <- cumsum(start); id[!x$complete] <- NA
  len <- table(id); k <- which(id == as.numeric(names(len)[which.max(len)]))
  list(hours = length(k), from = x$close[min(k)] - 3600, to = x$close[max(k)])
}
# For each pair of neighboring hours: are they further apart than an hour only because of maintenance hours between them?
maintenance_gap <- function(close) {
  gap <- diff(close); prev <- head(close, -1)
  vapply(seq_along(gap), function(i) gap[i] > 3600 && all(maintenance(seq(prev[i] + 3600, prev[i] + gap[i] - 3600, by = 3600))), TRUE)
}
