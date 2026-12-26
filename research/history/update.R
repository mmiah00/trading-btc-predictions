#!/usr/bin/env Rscript
# Downloads BTC history into data/history. Safe to stop and rerun: it only fetches what is missing.
#   Rscript research/history/update.R [first month, such as 2022-01] [folder]
source("research/history/sources.R")
args <- commandArgs(trailingOnly = TRUE)
since <- as.numeric(as.POSIXct(paste0(if (length(args)) args[1] else "2022-01", "-01"), tz = "UTC"))
dir <- if (length(args) > 1) args[2] else file.path("data", "history")
# Three different sites, so download from all of them at once.
jobs <- list(function() update_candles("coinbase", since, dir), function() update_candles("bitstamp", since, dir), function() update_settlements(dir))
r <- parallel::mclapply(jobs, function(f) tryCatch({ f(); NULL }, error = conditionMessage), mc.cores = 3, mc.preschedule = FALSE)
bad <- unlist(r)
if (length(bad)) stop("not finished, run again to continue: ", paste(bad, collapse = "; "))
cat("up to date\n")
