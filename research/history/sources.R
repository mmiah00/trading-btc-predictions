# Where BTC history comes from: public endpoints, no account needed.
#   coinbase, bitstamp   one-minute candles (both feed Kalshi's index)
#   settlements          Kalshi's official settlement value for every past KXBTCD event
kalshi_url <- "https://external-api-read.kalshi.com/trade-api/v2/"
iso <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%dT%H:%M:%SZ")
month_start <- function(t) as.numeric(as.POSIXct(format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%Y-%m-01"), tz = "UTC"))
next_month <- function(t) month_start(month_start(t) + 32 * 86400)

# Downloads every URL and returns the response bodies in order. `per_sec` keeps us under the site's limit.
# Stops if anything still fails after several tries, so a failure can't pass as missing data.
# `steady` sends requests one at a time at an even pace, for sites that refuse bursts.
fetch <- function(urls, per_sec, ok = function(body) TRUE, steady = FALSE) {
  out <- rep(NA_character_, length(urls)); size <- if (steady) 20 * per_sec else 2 * per_sec
  for (batch in split(seq_along(urls), ceiling(seq_along(urls) / size))) {
    todo <- batch
    for (try in 1:6) {
      began <- Sys.time()
      dir <- tempfile("fetch"); dir.create(dir); files <- file.path(dir, todo); cfg <- file.path(dir, "cfg")
      writeLines(sprintf('url = "%s"\noutput = "%s"', urls[todo], files), cfg)
      codes <- suppressWarnings(system2("curl", c("-sS", "--compressed", if (steady) c("--rate", paste0(per_sec, "/s")) else c("-Z", "--parallel-max", "4"), "-m", "60", "-A", "market-data-research/1.0",
        "-w", shQuote("%{filename_effective} %{http_code}\\n"), "-K", cfg), stdout = TRUE, stderr = FALSE,
        timeout = 120 + ceiling(3 * length(todo) / per_sec)))   # curl can hang after the computer sleeps
      good <- sub(" 200$", "", grep(" 200$", codes, value = TRUE))
      for (i in seq_along(todo)) if (files[i] %in% good) {
        body <- paste(readLines(files[i], warn = FALSE, encoding = "UTF-8"), collapse = "")
        if (isTRUE(tryCatch(ok(body), error = function(e) FALSE))) out[todo[i]] <- body
      }
      unlink(dir, recursive = TRUE)
      Sys.sleep(max(0, length(todo) / per_sec - as.numeric(difftime(Sys.time(), began, units = "secs"))))
      todo <- todo[is.na(out[todo])]
      if (!length(todo)) break
      if (try < 6) Sys.sleep(2^try)
    }
    if (length(todo)) stop("could not download ", urls[todo[1]])
  }
  out
}

# Each candle is labeled by the START of its minute, so it is only known 60 seconds later.
candle_sources <- list(
  coinbase = list(page = 300, per_sec = 8,
    url = function(from, to) sprintf("https://api.exchange.coinbase.com/products/BTC-USD/candles?granularity=60&start=%s&end=%s", iso(from), iso(to)),
    ok = function(b) startsWith(b, "["),
    parse = function(b) {
      m <- jsonlite::fromJSON(b)
      if (!length(m)) return(NULL)
      data.frame(start = m[, 1], open = m[, 4], high = m[, 3], low = m[, 2], close = m[, 5], volume = m[, 6])
    }),
  bitstamp = list(page = 1000, per_sec = 6,
    url = function(from, to) sprintf("https://www.bitstamp.net/api/v2/ohlc/btcusd/?step=60&limit=1000&start=%.0f&end=%.0f", from, to),
    ok = function(b) grepl('"ohlc"', b, fixed = TRUE),
    parse = function(b) {
      d <- jsonlite::fromJSON(b)$data$ohlc
      if (!length(d)) return(NULL)
      n <- function(x) as.numeric(d[[x]])
      data.frame(start = n("timestamp"), open = n("open"), high = n("high"), low = n("low"), close = n("close"), volume = n("volume"))
    }))

# One month of candles, sorted, without duplicates. Minutes with no candle are left out, not filled in.
get_month <- function(source, from, now = as.numeric(Sys.time())) {
  s <- candle_sources[[source]]
  to <- min(next_month(from), floor(now / 60) * 60) - 60   # last finished minute
  if (to < from) return(NULL)
  starts <- seq(from, to, by = 60 * s$page)
  bodies <- fetch(s$url(starts, pmin(starts + 60 * (s$page - 1), to)), s$per_sec, s$ok)
  d <- do.call(rbind, lapply(bodies, s$parse))
  if (is.null(d)) return(NULL)
  d <- d[d$start >= from & d$start <= to, ]
  d <- d[order(d$start), ]
  d <- d[!duplicated(d$start), ]
  stopifnot(d$start %% 60 == 0, d$low <= pmin(d$open, d$close), d$high >= pmax(d$open, d$close), d$low > 0, d$volume >= 0)
  d
}

update_candles <- function(source, since, dir) {
  out <- file.path(dir, "candles", paste0("exchange=", source))
  dir.create(out, showWarnings = FALSE, recursive = TRUE)
  now <- as.numeric(Sys.time()); m <- month_start(since)
  while (m < now) {
    f <- file.path(out, paste0(substr(iso(m), 1, 7), ".parquet"))
    # A month is final once it was downloaded at least an hour after it ended.
    if (!file.exists(f) || as.numeric(file.mtime(f)) < next_month(m) + 3600) {
      d <- get_month(source, m)
      if (!is.null(d)) { arrow::write_parquet(d, paste0(f, ".tmp")); file.rename(paste0(f, ".tmp"), f) }
      cat(sprintf("%s %s: %d minutes\n", source, substr(iso(m), 1, 7), NROW(d)))
    }
    m <- next_month(m)
  }
}

# Official values from a list of markets. Every market of an event carries the same value.
event_values <- function(m) {
  if (!NROW(m) || is.null(m$expiration_value)) return(NULL)
  d <- data.frame(event = m$event_ticker, close = as.numeric(as.POSIXct(m$close_time, format = "%Y-%m-%dT%H:%M:%S", tz = "UTC")),
                  value = suppressWarnings(as.numeric(gsub(",", "", m$expiration_value))))
  d <- unique(d[!is.na(d$value), ])
  if (anyDuplicated(d$event)) stop("two different settlement values for ", d$event[duplicated(d$event)][1])
  if (nrow(d)) d
}

# Kalshi keeps recent events in one place and older ones in another. Both are read newest first.
# Without an account it accepts only about two requests a second, so ask for many markets at once.
update_settlements <- function(dir) {
  dir.create(dir, showWarnings = FALSE, recursive = TRUE)
  f <- file.path(dir, "settlements.parquet"); mark <- file.path(dir, "settlements_progress.rds")
  have <- if (file.exists(f)) as.data.frame(arrow::read_parquet(f)) else NULL
  started <- NROW(have)
  at <- if (file.exists(mark)) readRDS(mark) else list(done = FALSE, cursor = "")   # where a first run stopped
  add <- function(d) {
    d <- d[!d$event %in% have$event, ]
    have <<- rbind(have, d)
    NROW(d)
  }
  save <- function() {
    d <- have[order(have$close), ]
    arrow::write_parquet(d, paste0(f, ".tmp")); file.rename(paste0(f, ".tmp"), f)
    saveRDS(at, mark)
  }
  page <- function(path, cursor, field) jsonlite::fromJSON(fetch(paste0(kalshi_url, path, if (nzchar(cursor)) paste0("&cursor=", cursor)), 2,
                                                                function(b) grepl(paste0('"', field, '"'), b, fixed = TRUE)))
  cursor <- ""
  repeat {
    x <- page("events?series_ticker=KXBTCD&status=settled&limit=200&with_nested_markets=true", cursor, "events")
    d <- event_values(dplyr::bind_rows(x$events$markets))
    new <- add(d)
    cursor <- if (is.null(x$cursor)) "" else x$cursor
    if (is.null(d) || !nzchar(cursor) || (at$done && !new)) break
  }
  save()
  cursor <- if (at$done) "" else at$cursor; pages <- 0
  repeat {
    x <- page("historical/markets?series_ticker=KXBTCD&limit=1000", cursor, "markets")
    new <- add(event_values(x$markets)); pages <- pages + 1
    cursor <- if (is.null(x$cursor)) "" else x$cursor
    if (!nzchar(cursor) || (at$done && !new)) break
    if (!at$done) at$cursor <- cursor
    if (pages %% 50 == 0) { save(); cat(sprintf("settlements: %d events, back to %s\n", nrow(have), substr(iso(min(have$close)), 1, 10))) }
  }
  at <- list(done = TRUE, cursor = ""); save()
  cat(sprintf("settlements: %d new, %d in total\n", nrow(have) - started, nrow(have)))
}
