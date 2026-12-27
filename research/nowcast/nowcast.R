#!/usr/bin/env Rscript
# Which source best estimates the index right now, and how well does each rebuild the settlement?
# (plan Sections 6.4 and 6.8, open question 1). Measured on our recordings; nothing here is fitted.
#   Rscript research/nowcast/nowcast.R [parquet_dir]
source("research/nowcast/functions.R"); o <- e7s_settings; options(width = 150)
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "parquet")
ix <- open_dataset(file.path(dir, "kalshi_index_5hz")) |> summarise(lo = min(recv_ns), hi = max(recv_ns)) |> collect()
lo <- as.numeric(ix$lo %/% 1000L) / 1e6; hi <- as.numeric(ix$hi %/% 1000L) / 1e6
when <- function(t) format(as.POSIXct(t, origin = "1970-01-01", tz = "UTC"), "%b %d %H:%M UTC")
main <- c("relay", "coinbase_bitstamp", "median_all", "mean_all"); each <- paste0("venue_", venues)

# One day at a time, every second, so memory stays small.
days <- seq(floor(lo / 86400) * 86400, hi, by = 86400); err <- list(); stl <- list()
for (d in days) {
  from <- max(d, lo + 60); to <- min(d + 86400, hi - 5); if (to <= from) next
  x <- load_e7s(dir, from - 60, to + 5); u <- seq(ceiling(from), floor(to), by = 1)
  cand <- nowcast_candidates(x, u, o); truth <- index_at(x, u)
  err[[length(err) + 1]] <- cand |> mutate(truth = truth)
  stl[[length(stl) + 1]] <- settlement_errors(x, c(main, each), o)
}
cand <- bind_rows(err); truth <- cand$truth; st <- bind_rows(stl)
cat(sprintf("Recorded %s to %s: %.1f hours. Index at $%s on average.\n", when(min(cand$time)), when(max(cand$time)),
            nrow(cand) / 3600, formatC(mean(truth, na.rm = TRUE), format = "f", digits = 0, big.mark = ",")))

show <- function(e) print(as.data.frame(e |> mutate(across(c(bias, sd, rmse, median_abs, p95_abs), ~ sprintf("%+.2f", .x)),
                                                    within_5 = sprintf("%.0f%%", 100 * within_5))), row.names = FALSE)
cat("\nEstimate of the index right now, minus the index stamped at that moment, in dollars, every second:\n")
show(nowcast_errors(cand, truth, main))
cat("\nEach exchange's mid minus the index (its usual premium or discount, and how much it wanders):\n")
show(nowcast_errors(cand, truth, each))

cat("\nSettlement rebuilt from each source over its 60 seconds, minus the settlement from the index, in basis points\n(1 bp is about $5 at this price):\n")
print(as.data.frame(st |> filter(is.finite(error_bp)) |> group_by(source) |>
  summarise(events = n(), bias = sprintf("%+.2f", mean(error_bp)), sd = sprintf("%.2f", sd(error_bp)), worst = sprintf("%+.2f", error_bp[which.max(abs(error_bp))]), .groups = "drop") |>
  arrange(match(source, c(main, each)))), row.names = FALSE)
saveRDS(list(errors = nowcast_errors(cand, truth, c(main, each)), settlement = st), file.path("data", "nowcast_results.rds"))
