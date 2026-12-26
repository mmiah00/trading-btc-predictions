#!/usr/bin/env Rscript
# Converts finished recorder files to Parquet. Safe to rerun: it only converts new files.
#   Rscript research/convert/convert.R [raw_dir] [parquet_dir]
args <- commandArgs(trailingOnly = TRUE)
here <- dirname(normalizePath(sub("^--file=", "", grep("^--file=", commandArgs(), value = TRUE)[1])))
root <- dirname(dirname(here))
raw_dir <- if (length(args) >= 1) args[1] else file.path(root, "data", "raw")
out_dir <- if (length(args) >= 2) args[2] else file.path(root, "data", "parquet")
source(file.path(here, "compile.R"))
compile_decoder(here)

int32_cols <- c("price_e4", "yes_price_e4", "last_price_e4", "yes_bid_e4", "yes_ask_e4", "settlement_value_e4",
                "avg_60s_n", "window_n")
bool_cols <- c("is_block", "is_replay")

write_table <- function(df, path) {
  tab <- arrow::arrow_table(df)
  for (n in intersect(int32_cols, names(tab))) tab[[n]] <- tab[[n]]$cast(arrow::int32())
  for (n in intersect(bool_cols, names(tab))) tab[[n]] <- tab[[n]]$cast(arrow::boolean())
  # Plain text, not factors: arrow cannot group factors whose levels differ between files.
  # Parquet still stores each distinct string once per file.
  for (n in names(df)[vapply(df, is.factor, TRUE)]) tab[[n]] <- tab[[n]]$cast(arrow::utf8())
  dir.create(dirname(path), recursive = TRUE, showWarnings = FALSE)
  tmp <- paste0(path, ".tmp")
  arrow::write_parquet(tab, tmp, compression = "zstd")
  if (!file.rename(tmp, path)) stop("cannot rename ", tmp)
}

# Recorder file names sort by start time; "crashed" files keep the same prefix.
raw <- list.files(raw_dir, pattern = "\\.jsonl\\.zst$", recursive = TRUE, full.names = TRUE)
if (!length(raw)) stop("no finished recorder files in ", raw_dir)
files <- data.frame(path = raw, base = sub("\\.jsonl\\.zst$", "", basename(raw)))
files$stream <- sub("_[0-9]{8}T[0-9]{6}Z.*$", "", files$base)
files$date <- basename(dirname(files$path))
files <- files[order(files$stream, files$base), ]

# Kept as raw files only: subscription replies, and REST books used by the recorder's checker.
skip <- grepl("_other$", files$stream) | files$stream == "kalshi_rest_book"
files <- files[!skip, ]
table_of <- function(stream) {
  if (stream == "kalshi_market_list") "kalshi_market"
  else if (stream == "recorder_events") "recorder_event"
  else if (startsWith(stream, "kalshi_")) stream
  else if (stream == "lmax_ticker" || endsWith(stream, "_trade")) "trade"
  else "quote"
}
files$table <- vapply(files$stream, table_of, "")
files$out <- file.path(out_dir, files$table, paste0("date=", files$date), paste0(files$base, ".parquet"))
files$state <- file.path(out_dir, "_state", paste0(files$base, ".rds"))
todo <- !file.exists(files$out)

convert_one <- function(f, state = NULL) {
  r <- decode_file(f$path, f$stream, state)
  # State first: if this stops between the two writes, the file is simply redone.
  if (!is.null(r$state)) {
    dir.create(dirname(f$state), recursive = TRUE, showWarnings = FALSE)
    saveRDS(r$state, f$state)
  }
  write_table(r$tables[[1]], f$out)
  data.frame(file = f$base, table = f$table, messages = r$lines, rows = nrow(r$tables[[1]]), bad = r$bad,
             unusable = if (is.null(r$unusable)) 0 else r$unusable, truncated = r$truncated,
             raw_mb = file.size(f$path) / 1e6, parquet_mb = file.size(f$out) / 1e6, error = r$first_error)
}

# Coinbase's book carries over between files, so its files run in order as one job.
jobs <- lapply(which(todo & files$stream != "coinbase_book"), function(i) i)
cb <- which(files$stream == "coinbase_book")
if (any(todo[cb])) jobs <- c(list(cb), jobs)
run_job <- function(idx) {
  arrow::set_cpu_count(2)
  if (length(idx) == 1 && files$stream[idx] != "coinbase_book") return(convert_one(files[idx, ]))
  out <- list()
  state <- NULL
  redo <- FALSE
  for (i in idx) {
    f <- files[i, ]
    # An older file that arrives late changes the books after it, so redo those too.
    if (file.exists(f$out) && file.exists(f$state) && !redo) { state <- readRDS(f$state); next }
    redo <- TRUE
    out[[length(out) + 1]] <- convert_one(f, state)
    state <- readRDS(f$state)
  }
  do.call(rbind, out)
}
if (!length(jobs)) { cat("Nothing new to convert.\n"); quit(status = 0) }
cores <- max(1L, min(6L, parallel::detectCores() %/% 2L))
# arrow is only used inside the workers: its threads do not survive forking.
res <- parallel::mclapply(jobs, function(j) tryCatch(run_job(j), error = function(e) paste(files$base[j[1]], conditionMessage(e))),
                          mc.cores = cores, mc.preschedule = FALSE)
failed <- !vapply(res, is.data.frame, TRUE)
log <- do.call(rbind, res[!failed])
if (!is.null(log)) {
  log_file <- file.path(out_dir, "_conversion_log.csv")
  log$converted_at <- format(Sys.time(), tz = "UTC", "%Y-%m-%dT%H:%M:%SZ")
  write.table(log, log_file, sep = ",", row.names = FALSE, append = file.exists(log_file), col.names = !file.exists(log_file))
  s <- aggregate(cbind(files = 1, messages, rows, bad, unusable, raw_mb, parquet_mb) ~ table, log, sum)
  s$raw_mb <- round(s$raw_mb, 1); s$parquet_mb <- round(s$parquet_mb, 1)
  print(s, row.names = FALSE)
  b <- log[log$bad > 0, ]
  if (nrow(b)) cat("\nWARNING: unreadable messages in", nrow(b), "file(s). First:", b$file[1], "-", b$error[1], "\n")
  if (any(log$truncated)) cat("Cut off by a crash, converted up to that point:", log$file[log$truncated], "\n")
}
if (any(failed)) { cat("\nFAILED:\n"); for (x in res[failed]) cat(" ", if (is.null(x)) "worker died" else as.character(x), "\n") }
quit(status = if (any(failed) || (!is.null(log) && any(log$bad > 0))) 1 else 0)
