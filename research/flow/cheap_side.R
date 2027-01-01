#!/usr/bin/env Rscript
# Registered test b_cheap_side_maker (research/registry/features.csv, registered 2026-12-29): do resting orders filled
# where the taker paid at least 10 and under 35 cents for its side, 30 to 60 minutes before settlement, earn at
# settlement? The slice and the pass rule are in research/flow/functions.R (in_cheap_side, cheap_side_verdict).
#   Rscript research/flow/cheap_side.R stage1     events settling February to October 2026 that are not in the flow
#                                                 study's sample (research/flow/download.R --stage1)
#   Rscript research/flow/cheap_side.R november   once, only after stage 1 passed; every event settling in November 2026,
#                                                 the confirmation stretch, logged in research/registry/holdout.csv
#                                                 (research/flow/download.R --november). The six 4-hour blocks of the
#                                                 settlement hour are printed beside its verdict, not part of it (added
#                                                 2026-12-31 after stage 1 showed 08-12 New York below zero, before any
#                                                 November trade was read)
source("research/flow/functions.R"); o <- cheap_side_settings
args <- commandArgs(trailingOnly = TRUE); stage <- if (length(args)) args[1] else ""
dir <- file.path("data", "history"); saved <- file.path(dir, "cheap_side_stage1.rds"); saved_nov <- file.path(dir, "cheap_side_november.rds"); holdout <- file.path("research", "registry", "holdout.csv")
if (!stage %in% c("stage1", "november")) stop("say which stage: stage1 or november")
show <- function(v) cat(sprintf("%s events on %d days, %s trades, %s contracts in the slice.\nResting order's profit per contract: %+.2f cents (%+.2f to %+.2f). %s\n",
                                format(v$events, big.mark = ","), v$days, format(v$trades, big.mark = ","), format(round(v$contracts), big.mark = ","),
                                100 * v$estimate, 100 * v$low, 100 * v$high, if (v$pass) "PASS" else "FAIL"))
row <- function(x) cat(sprintf("  %-18s %+6.2f (%+.2f to %+.2f) cents  %s events  %s\n", as.character(x$group), 100 * x$estimate, 100 * x$low, 100 * x$high,
                               format(x$events, big.mark = ","), if (x$pass) "pass" else if (x$estimate > 0) "positive" else if (x$high < 0) "BELOW ZERO" else "negative"))

if (stage == "stage1") {
  files <- list.files(file.path(dir, "kalshi_trades_stage1"), "\\.parquet$", full.names = TRUE)
  if (!length(files)) stop("no stage 1 trades: run research/flow/download.R --stage1")
  sampled <- unique(unlist(lapply(list.files(file.path(dir, "kalshi_trades"), "\\.parquet$", full.names = TRUE),
                                  function(f) unique(arrow::read_parquet(f, col_select = "event")$event))))
  got <- unique(unlist(lapply(files, function(f) unique(arrow::read_parquet(f, col_select = "event")$event))))
  if (any(got %in% sampled)) stop("stage 1's trades include events from the flow study's sample")
  v <- cheap_side_verdict(cheap_side_days(files, o), o)
  cat("b_cheap_side_maker, stage 1: events settling 2026-02-01 to 2026-11-01 outside the flow study's sample\n"); show(v)
  # Plateau checks (plan Decision 90): reported, not part of the registered pass rule.
  pl <- cheap_side_plateau(cheap_side_plateau_days(files, o), o)
  cat("\nPlateau checks (Decision 90; reported beside the verdict, not part of it)\nEach limit moved 20% either way, one at a time; each must pass the same rule:\n")
  for (i in seq_len(nrow(pl$neighbors))) row(pl$neighbors[i, ])
  cat("Calendar months (at least two-thirds positive, none entirely below zero):\n"); for (i in seq_len(nrow(pl$months))) row(pl$months[i, ])
  cat("4-hour blocks of the settlement hour, New York time (at least two-thirds positive, none entirely below zero):\n"); for (i in seq_len(nrow(pl$hours))) row(pl$hours[i, ])
  cat(if (pl$holds) "The plateau checks hold.\n" else "The plateau checks do not hold.\n")
  saveRDS(c(v, list(run = format(Sys.time(), tz = "UTC", usetz = TRUE), plateau = pl)), saved)
  cat(if (v$pass) "\nStage 1 passed: the November confirmation may run once (cheap_side.R november).\n" else "\nStage 1 failed: the test stops here, and November stays unused.\n")
} else {
  if (!file.exists(saved) || !isTRUE(readRDS(saved)$pass)) stop("November runs only after stage 1 has passed")
  log <- read.csv(holdout, stringsAsFactors = FALSE)
  if (any(log$test == "b_cheap_side_maker")) stop("November has already been used for b_cheap_side_maker")
  files <- list.files(file.path(dir, "kalshi_trades_november"), "\\.parquet$", full.names = TRUE)
  if (!length(files)) stop("no November trades: run research/flow/download.R --november")
  v <- cheap_side_verdict(cheap_side_days(files, o), o)
  cat("b_cheap_side_maker, November confirmation\n"); show(v)
  hours <- cheap_side_groups(cheap_side_plateau_days(files, o)$hours, "hours", o); m <- hours[hours$group == "08-12", ]
  cat("\n4-hour blocks of the settlement hour, New York time (printed beside the verdict, not part of it):\n"); for (i in seq_len(nrow(hours))) row(hours[i, ])
  saveRDS(c(v, list(run = format(Sys.time(), tz = "UTC", usetz = TRUE), hours = hours)), saved_nov)
  write.table(data.frame(date = format(Sys.Date()), test = "b_cheap_side_maker", stretch = "confirmation", period = "2026-11-01 to 2026-11-30",
                         result = sprintf("%s: %+.2f cents per contract (%+.2f to %+.2f); settling 08-12 New York %+.2f (%+.2f to %+.2f)", if (v$pass) "pass" else "fail",
                                          100 * v$estimate, 100 * v$low, 100 * v$high, 100 * m$estimate, 100 * m$low, 100 * m$high)),
              holdout, sep = ",", append = TRUE, row.names = FALSE, col.names = FALSE, qmethod = "double")
}
