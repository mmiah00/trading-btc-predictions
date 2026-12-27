# The last BRTI value Kalshi relayed, read from the recorder's files on the same machine (plan Section 6.4).
# On our recordings it was within $1.59 (spread) of the index stamped at that moment, against $3.52 for the
# Coinbase-Bitstamp average, which also ran $1.89 high (research/nowcast/nowcast.R).
# The recorder flushes its open file every 5 seconds, so the newest line is a few seconds old at most.
#   latest_relay(dir)   list(value, age, source_ts) or NULL if there is none newer than max_age seconds
recorder_data <- Sys.getenv("RECORDER_DATA", path.expand("~/recorder/data/raw"))

latest_relay <- function(dir = recorder_data, now = as.numeric(Sys.time()), max_age = 10) {
  base <- file.path(dir, "kalshi_index_5hz"); if (!dir.exists(base) || !nzchar(Sys.which("zstd"))) return(NULL)
  days <- sort(list.files(base, pattern = "^\\d{4}-\\d{2}-\\d{2}$")); if (!length(days)) return(NULL)
  files <- sort(list.files(file.path(base, tail(days, 1)), pattern = "^kalshi_index_5hz_.*\\.jsonl\\.zst(\\.part)?$", full.names = TRUE))
  if (!length(files)) return(NULL)
  # The open file ends mid-frame, so zstd reports an error after printing everything flushed so far.
  line <- suppressWarnings(system2("sh", c("-c", shQuote(sprintf("zstd -dc %s 2>/dev/null | tail -n 1", shQuote(tail(files, 1))))), stdout = TRUE))
  if (!length(line) || !nzchar(line[1])) return(NULL)
  x <- tryCatch(jsonlite::fromJSON(line[1]), error = function(e) NULL); if (is.null(x)) return(NULL)
  value <- suppressWarnings(as.numeric(x$d$msg$value_usd)); recv <- as.numeric(x$r) / 1e9
  if (!isTRUE(value > 0) || !is.finite(recv) || now - recv > max_age || now - recv < -5) return(NULL)
  list(value = value, age = now - recv, source_ts = as.numeric(x$d$msg$source_ts_ms) / 1000)
}
