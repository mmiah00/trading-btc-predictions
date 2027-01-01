#!/usr/bin/env Rscript
# A maker rule's shadow quoting so far: Rscript research/maker/shadow_report.R [dir]
# Reads engine/build/kalshi_shadow's orders.csv, trades.csv and events.csv: E9-M's by default (data/shadow_maker), or
# E10-M's from data/shadow_favorite (copy both from the server with engine/deploy/pull_shadow.sh). Not pass or fail: it
# bounds the fill rate and shows whether fills tend to come just before p1 moves against the order; for E10-M, also
# how often the p1 margin alone stops a quote. Markouts are in cents per contract; (n) is a standard error.
source("research/maker/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "shadow_maker")
s <- shadow_read(dir); f <- fills(s$orders)
e10m <- "seconds_in_range" %in% names(s$events)   # E10-M's files have it
rule <- if (e10m) "E10-M" else "E9-M"
utc <- function(ms) format(as.POSIXct(ms / 1000, origin = "1970-01-01", tz = "UTC"), "%b %d %H:%M")
show <- function(x) print(as.data.frame(x), row.names = FALSE)

cat(sprintf("%s's shadow quoting, hours settling %s to %s UTC.\n", rule, utc(min(s$events$settles)), utc(max(s$events$settles))))
cat("generous: any trade on our side at our price fills us. strict: we wait behind the whole queue we joined.\n")
cat("The truth lies between. Latency is the 1-second placeholder until it's measured (Decision 85).\n\n")

cat(sprintf("Hours (%s needs about a quarter of all hours to fill to reach 300 fills in 8 weeks):\n", rule))
show(hours_table(s$events))
if (e10m) {
  cat("\nThe p1 margin: seconds with a strike in the price range, the share of them no strike cleared the margin, and hours\n")
  cat("with a strike in range that never cleared it:\n")
  show(margin_table(s$events))
}

cat("\nFills: average price and p1 at the fill (cents), markouts and settlement profit (cents per contract):\n")
if (nrow(f)) show(markout_table(f)) else cat("none yet\n")

if (nrow(f) && e10m) {
  cat("\nBy the side bought:\n")
  show(side_table(f))
}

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
  cat(sprintf("\nWhy quoting wasn't allowed inside the window (hours of the strict run; the %s cutoff is in every hour):\n",
              if (e10m) "30-minute" else "10-minute"))
  show(data.frame(reason = names(tapply(secs, why, sum)), hours = round(as.numeric(tapply(secs, why, sum)) / 3600, 1)) |> arrange(desc(hours)))
}
