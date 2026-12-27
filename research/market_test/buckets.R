#!/usr/bin/env Rscript
# The track B baseline by edge-map bucket (plan Section 2.3): how far the model is from Kalshi's prices, and what
# pretend trades make, charged the fee for one-contract orders as at $25. Reads market_test_corrected.rds (report.R --corrected).
#   Rscript research/market_test/buckets.R [folder]
# Same events and quotes as the Phase 1 edge test (2026-02 to 2026-10); this only breaks its results down further.
source("research/market_test/functions.R"); source("research/model/functions.R")
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
d <- readRDS(file.path(dir, "market_test_corrected.rds"))
o <- test_settings; o$contracts <- 1
w <- readRDS(file.path(dir, "trust.rds"))$w
d$p_trust <- d$mid + w * (d$p_model - d$mid)                      # what paper trading uses (Decision 50)
show <- function(x) print(as.data.frame(x), row.names = FALSE)
ci <- function(x, event, k = 1, f = "%+.4f (%+.4f to %+.4f)") { v <- by_event(x, event) * k; sprintf(f, v[1], v[2], v[3]) }
d$base <- log_loss(d$p_market, d$won)
cat(sprintf("%d events, %d strike prices, February to October 2026. Buckets by Kalshi's own width: near |z| < 0.5, middle 0.5 to 1.5, far above 1.5.\n",
            n_distinct(d$event), nrow(d)))

cat("\n1. Log loss minus Kalshi's fitted curve (below 0 beats Kalshi), 95% interval over events.\n",
    "   model: our center and width. blend: fitted on earlier months only. trusted: Kalshi's mid plus ", w, " of the way to the model\n",
    "   (w was fitted on these same months, so it flatters itself a little).\n", sep = "")
show(d |> group_by(left, bucket) |> summarise(prices = n(), kalshi = round(mean(base), 4),
  model = ci(log_loss(p_model, won) - base, event), trusted = ci(log_loss(p_trust, won) - base, event), .groups = "drop") |> arrange(-left, bucket))
b <- d[!is.na(d$p_blend), ]
cat("\n   Blend, on the months it could be fitted for:\n")
show(b |> group_by(left, bucket) |> summarise(prices = n(), blend = ci(log_loss(p_blend, won) - base, event), .groups = "drop") |> arrange(-left, bucket))

cat("\n2. Pretend trades: cents per contract after the one-contract fee, held to settlement, when the edge looks bigger than 1 cent.\n",
    "   Every strike that qualifies counts, so there can be several per event; the interval resamples events.\n", sep = "")
one <- function(x, name) {
  x$pnl <- trade(x, x[[name]], 0, o); x$late <- trade(x, x[[name]], 1, o)
  x |> filter(!is.na(pnl)) |> group_by(left, bucket) |>
    summarise(using = name, trades = n(), events = n_distinct(event), cents = ci(pnl, event, 100, "%+.2f (%+.2f to %+.2f)"),
              minute_late = sprintf("%+.2f", 100 * mean(late, na.rm = TRUE)), .groups = "drop")
}
show(bind_rows(one(d, "p_model"), one(d, "p_trust"), one(b, "p_blend")) |> filter(trades >= 30) |> arrange(using, -left, bucket))
cat("\n   Fees at one contract against 100, on the same trades (model, all buckets): ")
x <- d; o100 <- o; o100$contracts <- 100
cat(sprintf("%+.2f and %+.2f cents per contract.\n", 100 * mean(trade(x, x$p_model, 0, o), na.rm = TRUE), 100 * mean(trade(x, x$p_model, 0, o100), na.rm = TRUE)))
