# Shared by the dashboard's R jobs (dashboard-build-plan.md, milestone 7):
#   publisher/forecast.R  every 5 minutes: the model's width for the coming hour, for the C++ live publisher
#   publisher/reports.R   every hour: settled signals, the portfolio and (daily) the calibration report
# Run from the project root. Everything below is a plain function, tested in publisher/tests/test_publisher.R.
publisher_settings <- list(
  state = Sys.getenv("PUBLISHER_STATE", file.path("data", "publisher")),   # what the jobs and the publisher share
  paper_log = Sys.getenv("PAPER_LOG", file.path("data", "paper_trades.csv")),
  recorder = Sys.getenv("RECORDER_DATA", path.expand("~/recorder/data/raw")),
  # The paper record starts with model version 6 (December 28, 2026): one contract per trade and Kalshi's fee as
  # charged. Earlier versions sized and charged differently, so mixing them in would misstate the record.
  paper_from_version = 6,
  signal_hours = 24,                  # the page shows the signals of the past day
  quantiles = 50,                     # the page's 50 outcomes, at probabilities (i + 0.5) / 50
  fan = c(0.05, 0.25, 0.75, 0.95),    # the page's fan bands
  levels = seq(0.05, 0.95, by = 0.1), # calibration: the model's chance of settling at or below each of its quantiles
  candle_days = 8                     # minutes the volatility model reads (as in predict.R)
)

iso_z <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%Y-%m-%dT%H:%M:%SZ")
ny_date <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "America/New_York"), "%Y-%m-%d")

# Quantile of the model's shape (a Student-t rescaled to unit variance), the inverse of pricingcore::shape_cdf.
shape_z <- function(p, nu) if (is.infinite(nu)) qnorm(p) else qt(p, nu) * sqrt((nu - 2) / nu)

# Writes a file so that a reader never sees half of it.
write_atomic <- function(text, file) {
  dir.create(dirname(file), showWarnings = FALSE, recursive = TRUE)
  tmp <- paste0(file, ".tmp"); writeLines(text, tmp, useBytes = TRUE); invisible(file.rename(tmp, file))
}
to_json <- function(x) jsonlite::toJSON(x, auto_unbox = TRUE, digits = NA, na = "null", null = "null")

# ---- forecast.R ----

# The last `days` of one-minute candles from Coinbase and Bitstamp, as predict.R reads them, kept in `cache` so each run
# downloads only the newest minutes. The last 10 minutes are always fetched again, since a candle can change just after
# its minute ends.
recent_candles <- function(source, last, cache, days = publisher_settings$candle_days) {
  s <- candle_sources[[source]]; have <- if (file.exists(cache)) readRDS(cache) else NULL
  full <- last - days * 86400; cols <- c("start", "open", "high", "low", "close", "volume")
  # Only the newest minutes when the cache already reaches back far enough; everything otherwise.
  from <- if (NROW(have) && min(have$start) <= full + 600) max(full, max(have$start) - 600) else full
  a <- seq(from, last, by = 60 * s$page)
  new <- do.call(rbind, lapply(fetch(s$url(a, pmin(a + 60 * (s$page - 1), last)), s$per_sec, s$ok), s$parse))
  d <- rbind(if (NROW(new)) new[, cols], if (NROW(have)) have[, cols]); d <- d[!duplicated(d$start), ]   # newest download first, so it wins
  d <- d[d$start >= last - days * 86400 & d$start <= last, ]; d <- d[order(d$start), ]
  saveRDS(d, paste0(cache, ".tmp")); file.rename(paste0(cache, ".tmp"), cache)
  d <- d[d$volume > 0, ]; d$avg <- (d$open + d$high + d$low + d$close) / 4; d
}

# The index Kalshi relayed at `now` (the last value received at or before it), from the recorder's hourly file.
# Works for a replay of old files as well as live. NULL when there is none from the last `max_age` seconds.
relay_at <- function(now, dir = publisher_settings$recorder, max_age = 10) {
  start <- as.POSIXct(floor(now / 3600) * 3600, origin = "1970-01-01", tz = "UTC")
  f <- Sys.glob(file.path(dir, "kalshi_index_5hz", format(start, "%Y-%m-%d"), paste0("kalshi_index_5hz_", format(start, "%Y%m%dT%H%M%SZ"), ".jsonl.zst*")))
  # zstd is on the server; elsewhere the recorder's own reader does the same.
  cat_cmd <- if (nzchar(Sys.which("zstd"))) "zstd -dc" else if (file.exists("recorder/build/verify")) "recorder/build/verify --cat" else ""
  if (!length(f) || !nzchar(cat_cmd)) return(NULL)
  # An open file ends mid-frame, so the reader stops with an error after printing everything flushed so far.
  lines <- suppressWarnings(system2("sh", c("-c", shQuote(sprintf("%s %s 2>/dev/null; true", cat_cmd, shQuote(f[1])))), stdout = TRUE))
  r <- as.numeric(sub('^\\{"r":([0-9]+),.*', "\\1", lines)) / 1e9; k <- which(is.finite(r) & r <= now)
  if (!length(k)) return(NULL)
  x <- tryCatch(jsonlite::fromJSON(lines[max(k)]), error = function(e) NULL)
  value <- suppressWarnings(as.numeric(x$d$msg$value_usd)); at <- r[max(k)]
  if (!isTRUE(value > 0) || now - at > max_age) return(NULL)
  list(value = value, age = now - at)
}

# The forecast the live publisher scales second by second until the next one, 5 minutes later.
#   variance  of the log change from `tau` seconds before the close to the settlement (as predict.R's live_variance)
#   scale, nu the width and tail correction for this horizon and day type
#   z, z_fan  the shape's quantiles at the page's 50 outcome probabilities and its fan bands
forecast_params <- function(model, m, close, made, release = character(), o = model_settings, p = publisher_settings) {
  left <- round((close - (max(m$start) + 60)) / 60)
  var <- live_variance(model, m, close, o)
  cal <- if (is.null(model$calibration)) c(scale = 1, nu = o$nu) else calibration_for(model$calibration, left, close)[1, ]
  nu <- cal[["nu"]]
  list(made = iso_z(made), close = iso_z(close), left = left, tau = left * 60, variance = var, scale = cal[["scale"]], nu = nu,
       modelVersion = as.character(if (is.null(model$version)) 1 else model$version),
       status = if (length(release)) "release" else "ok", release = paste(unique(release), collapse = " "),
       z = shape_z((seq_len(p$quantiles) - 0.5) / p$quantiles, nu), zFan = shape_z(p$fan, nu))
}

# ---- reports.R ----

# Kalshi's official settlement value of each event, cached in `cache` (event, close, value). An event is looked up once
# it has closed; until Kalshi publishes its value it is left out and asked again next time.
settlement_values <- function(events, closes, cache, now, lookup = kalshi_value) {
  have <- if (file.exists(cache)) read.csv(cache, colClasses = c("character", "numeric", "numeric")) else
    data.frame(event = character(), close = numeric(), value = numeric())
  todo <- unique(events[!events %in% have$event & closes <= now - 60])
  if (length(todo)) {
    got <- vapply(todo, lookup, 0)
    k <- is.finite(got)
    if (any(k)) {
      have <- rbind(have, data.frame(event = todo[k], close = closes[match(todo[k], events)], value = got[k]))
      write_atomic(c("event,close,value", sprintf('"%s",%.0f,%.2f', have$event, have$close, have$value)), cache)
    }
  }
  have
}
kalshi_value <- function(ev) {
  for (tier in c("markets", "historical/markets")) {
    m <- jsonlite::fromJSON(fetch(paste0(kalshi_url, tier, "?limit=1&event_ticker=", ev), 2, function(b) grepl('"markets"', b, fixed = TRUE)))$markets
    if (NROW(m)) return(suppressWarnings(as.numeric(gsub(",", "", m$expiration_value[1]))))
  }
  NA_real_
}

# Paper trades from predict.R's log, from the first version the record counts. One row per contract bought.
paper_trades <- function(log, from_version = publisher_settings$paper_from_version) {
  if (!file.exists(log)) return(NULL)
  d <- read.csv(log, stringsAsFactors = FALSE)
  if (is.null(d$version)) d$version <- 1
  if (is.null(d$contracts)) d$contracts <- 1
  if (is.null(d$nu)) d$nu <- model_settings$nu
  d$version[is.na(d$version)] <- 1; d$nu[is.na(d$nu)] <- model_settings$nu
  d[d$version >= from_version & d$side %in% c("YES", "NO") & is.finite(d$contracts) & d$contracts > 0, ]
}

# Each trade's result once its event has settled: won, dollars after the fee (cost includes it), and pct, the dollars
# as a percentage of the bankroll the trade was sized for (predict.R logs it; model_settings' if missing). Only pct
# is published: the page never shows the account's size.
score_trades <- function(d, values) {
  d$value <- values$value[match(d$event, values$event)]
  d <- d[is.finite(d$value), ]
  d$won <- (d$value > d$strike) == (d$side == "YES")
  d$dollars <- (as.numeric(d$won) - d$cost) * d$contracts
  bankroll <- if (is.null(d$bankroll)) rep(model_settings$bankroll, nrow(d)) else d$bankroll
  bankroll[!is.finite(bankroll) | bankroll <= 0] <- model_settings$bankroll
  d$pct <- 100 * d$dollars / bankroll
  d
}

# The latest hourly settlement by which every trade has its result: nothing after it counts yet.
settled_through <- function(trades, scored, now) {
  t <- floor(now / 3600) * 3600
  waiting <- trades$close[trades$close <= t & !trades$event %in% scored$event]
  if (length(waiting)) t <- min(waiting) - 3600
  t
}

# One book (paper or live) for the page: results by New York day and a summary, as percentages of the bankroll (simple
# sums, not compounded). An event's result is the sum of its trades (two decisions an hour bet on the same
# settlement). The 95% range and the drawdown treat events as the unit, since trades in one hour win or lose together.
book <- function(scored, through, min_events = 10) {
  d <- scored[scored$close <= through, ]
  if (!NROW(d)) return(list(days = list(), summary = list(netPct = 0, events = 0L, meanPerEventPct = NULL, ci95Pct = NULL, maxDrawdownPct = 0)))
  e <- aggregate(pct ~ event + close, d, sum); e <- e[order(e$close), ]; e$day <- ny_date(e$close)
  days <- do.call(rbind, lapply(split(e, e$day), function(x) data.frame(date = x$day[1], events = nrow(x), netPct = round(sum(x$pct), 2))))
  days <- days[order(days$date), ]; rownames(days) <- NULL
  n <- sum(days$events); net <- round(sum(days$netPct), 2); cum <- c(0, cumsum(e$pct))
  ci <- if (n >= min_events) { m <- mean(e$pct); h <- qt(0.975, n - 1) * sd(e$pct) / sqrt(n); round(c(m - h, m + h), 4) } else NULL
  list(days = days, summary = list(netPct = net, events = n, meanPerEventPct = round(net / n, 4), ci95Pct = ci,
                                   maxDrawdownPct = round(max(cummax(cum) - cum), 2)))
}

portfolio <- function(paper, through, generated, live = paper[0, ]) {
  list(schemaVersion = 1L, generatedAt = iso_z(generated), isSample = FALSE, settledThrough = iso_z(through),
       live = book(live, through), paper = book(paper, through))
}

# The paper trades of the past day as signals. The model's own chance (Layer 1) is recomputed from the logged center,
# width and tails: the trusted chance in the log blends in Kalshi's price, which the page must not show.
signals <- function(scored, through, generated, hours = publisher_settings$signal_hours) {
  d <- scored[scored$close <= through & scored$close > generated - hours * 3600, ]
  d <- d[order(d$made), ]
  yes <- mapply(function(z, nu) shape_cdf(z, nu), (d$center - d$strike) / d$width, d$nu)   # shape_cdf takes one nu at a time
  if (!length(yes)) yes <- numeric()
  s <- data.frame(madeAt = iso_z(d$made), settledAt = iso_z(d$close), side = ifelse(d$side == "YES", "above", "below"),
                  modelProbability = round(ifelse(d$side == "YES", yes, 1 - yes), 3), won = d$won,
                  level = round(d$strike + 0.01, 2), settlementValue = round(d$value, 2))
  list(schemaVersion = 1L, generatedAt = iso_z(generated), isSample = FALSE, signals = if (nrow(s)) s else list())
}

# How the model's forecasts did once settled. For each logged forecast and each level p, the model gave a chance p that
# the settlement ends at or below its p-quantile; each bin is how often that happened. The 95% range treats each event
# as one cluster, since its forecasts share one settlement. Coverage: how often settlement fell inside the middle 50%
# and 90% of the forecast.
calibration <- function(f, values, through, generated, levels = publisher_settings$levels) {
  f$value <- values$value[match(f$event, values$event)]
  f <- f[is.finite(f$value) & f$close <= through, ]
  base <- list(schemaVersion = 1L, generatedAt = iso_z(generated), isSample = FALSE)
  if (!nrow(f)) return(c(base, list(forecasts = 0L, events = 0L, bins = list(), coverage50 = NULL, coverage90 = NULL)))
  width <- f$center * sqrt(f$variance) * f$scale
  q <- function(p) f$center + width * vapply(f$nu, function(nu) shape_z(p, nu), 0)
  bins <- do.call(rbind, lapply(levels, function(p) {
    y <- as.numeric(f$value <= q(p)); obs <- mean(y); n <- length(y)
    g <- tapply(y - obs, f$event, sum); k <- length(g)
    se <- if (k > 1) sqrt(sum(g^2) * k / (k - 1)) / n else 0
    data.frame(forecast = p, observed = round(obs, 4), low = round(max(0, obs - 1.96 * se), 4), high = round(min(1, obs + 1.96 * se), 4), n = n)
  }))
  inside <- function(lo, hi) round(mean(f$value >= q(lo) & f$value <= q(hi)), 4)
  c(base, list(forecasts = sum(bins$n), events = length(unique(f$event)), bins = bins,
               coverage50 = inside(0.25, 0.75), coverage90 = inside(0.05, 0.95)))
}

# Uploads a report through the dashboard's Worker, which checks it against the data contract before saving it.
# The secrets go to curl on its standard input, so they never appear in the process list.
upload_report <- function(name, file, env = Sys.getenv(c("RELAY_URL", "PUBLISH_TOKEN", "CF_ACCESS_CLIENT_ID", "CF_ACCESS_CLIENT_SECRET"))) {
  if (!nzchar(env[["RELAY_URL"]]) || !nzchar(env[["PUBLISH_TOKEN"]])) stop("RELAY_URL and PUBLISH_TOKEN are needed to upload")
  q <- function(x) gsub('(["\\\\])', "\\\\\\1", x)
  cfg <- c(sprintf('url = "%s/reports/%s"', sub("/$", "", env[["RELAY_URL"]]), name), 'request = "PUT"',
           sprintf('upload-file = "%s"', q(normalizePath(file))), 'header = "Content-Type: application/json"',
           'user-agent = "where-btc-publisher/1.0"', sprintf('header = "Authorization: Bearer %s"', q(env[["PUBLISH_TOKEN"]])),
           if (nzchar(env[["CF_ACCESS_CLIENT_ID"]])) c(sprintf('header = "CF-Access-Client-Id: %s"', q(env[["CF_ACCESS_CLIENT_ID"]])),
                                                       sprintf('header = "CF-Access-Client-Secret: %s"', q(env[["CF_ACCESS_CLIENT_SECRET"]]))),
           'silent', 'show-error', 'max-time = 30', 'write-out = "\\n%{http_code}"')
  out <- suppressWarnings(system2("curl", c("-K", "-"), input = cfg, stdout = TRUE, stderr = TRUE))
  code <- tail(out, 1)
  if (!identical(code, "200")) stop(sprintf("uploading %s failed (HTTP %s): %s", name, code, paste(head(out, -1), collapse = " ")))
  invisible(TRUE)
}
