#!/usr/bin/env Rscript
# E9-M's shadow quoting so far: Rscript research/maker/shadow_report.R [dir]
# Reads engine/build/kalshi_shadow's orders.csv, trades.csv and events.csv (default data/shadow_maker; copy them from
# the server with engine/deploy/pull_shadow.sh). Not pass or fail: it bounds the fill rate and shows whether fills
# tend to come just before p1 moves against the order. Markouts are in cents per contract; (n) is a standard error.
source("research/maker/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "shadow_maker")
s <- shadow_read(dir); f <- fills(s$orders)
utc <- function(ms) format(as.POSIXct(ms / 1000, origin = "1970-01-01", tz = "UTC"), "%b %d %H:%M")
show <- function(x) print(as.data.frame(x), row.names = FALSE)

cat(sprintf("Shadow quoting, hours settling %s to %s UTC.\n", utc(min(s$events$settles)), utc(max(s$events$settles))))
cat("generous: any YES-taking trade at our price fills us. strict: we wait behind the whole queue we joined.\n")
cat("The truth lies between. Latency is the 1-second placeholder until it's measured (Decision 85).\n\n")

cat("Hours (E9-M needs about a quarter of hours to fill to reach 300 fills in 8 weeks):\n")
show(hours_table(s$events))

cat("\nFills: average price and p1 at the fill (cents), markouts and settlement profit (cents per contract):\n")
if (nrow(f)) show(markout_table(f)) else cat("none yet\n")

if (nrow(f)) {
  cat("\n300-second markout by time left and by session:\n")
  show(f |> group_by(model, left) |> summarise(fills = n(), M300 = mean_se(m300), .groups = "drop") |> arrange(desc(model), left))
  show(f |> group_by(model, tier) |> summarise(fills = n(), M300 = mean_se(m300), .groups = "drop") |> arrange(desc(model), tier))
  inflight <- f |> filter(in_flight)
  if (nrow(inflight)) cat(sprintf("\nFills while a cancel was in flight: %s; their 300-second markout %s.\n",
                                  paste(sprintf("%s %d", inflight |> count(model) |> pull(model), inflight |> count(model) |> pull(n)), collapse = ", "),
                                  mean_se(inflight$m300)))
  unknown <- sum(is.na(f$result))
  if (unknown) cat(sprintf("%d fills have no result from Kalshi yet.\n", unknown))
}

cat("\nOrders, by how they ended (life in seconds from going live; queue ahead in contracts):\n")
show(order_table(s$orders))

blocked <- unlist(strsplit(s$events$blocked[s$events$model == "strict"], "; "))
if (length(blocked)) {
  why <- sub(": .*", "", blocked); secs <- as.numeric(sub(" s$", "", sub(".*: ", "", blocked)))
  cat("\nWhy quoting wasn't allowed inside the window (hours of the strict run; the 10-minute cutoff is in every hour):\n")
  show(data.frame(reason = names(tapply(secs, why, sum)), hours = round(as.numeric(tapply(secs, why, sum)) / 3600, 1)) |> arrange(desc(hours)))
}
