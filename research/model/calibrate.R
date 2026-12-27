#!/usr/bin/env Rscript
# Tests the width and tail correction on past hours: each month is corrected using only earlier months.
#   Rscript research/model/calibrate.R [folder]
source("research/model/functions.R"); o <- model_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
d <- readRDS(file.path(dir, "volatility_forecasts.rds")); d$var <- d[[o$vol]]
month <- format(as.POSIXct(d$close - 1, origin = "1970-01-01", tz = "UTC"), "%Y-%m"); d$scale <- NA_real_; d$nu <- NA_real_
for (mo in sort(unique(month))[-seq_len(o$train_months)]) {
  te <- month == mo; cal <- fit_calibration(d[month < mo, ])
  c <- calibration_for(cal, d$left[te], d$close[te]); d$scale[te] <- c[, "scale"]; d$nu[te] <- c[, "nu"]
}
d <- d[!is.na(d$scale), ]; d$type <- day_type(d$close)
before <- log_score(d$settle, d$spot, d$var, o$nu); after <- log_score(d$settle, d$spot, d$var * d$scale^2, d$nu)
z0 <- abs(log(d$settle / d$spot)) / sqrt(d$var); z1 <- z0 / d$scale
cat(sprintf("Tested on %d hours, %s to %s, each month corrected from earlier months only.\n", length(unique(d$close)),
            format(as.POSIXct(min(d$close), origin = "1970-01-01", tz = "UTC"), "%b %Y"), format(as.POSIXct(max(d$close), origin = "1970-01-01", tz = "UTC"), "%b %Y")))
cat("inside: share within one width, before and after. expected: what a correct width gives. gain: log score, above 0 is better.\n\n")
r <- d |> mutate(b = before, a = after, z0, z1) |> group_by(left, type) |> group_modify(~ {
  g <- by_week(.x$a - .x$b, .x$close)
  tibble(hours = nrow(.x), scale = round(mean(.x$scale), 3), nu = round(mean(.x$nu), 2), inside_before = round(mean(.x$z0 < 1), 3), inside_after = round(mean(.x$z1 < 1), 3),
         expected_after = round(mean(inside_expected(.x$nu)), 3), gain = sprintf("%+.4f (%+.4f to %+.4f)", g[1], g[2], g[3]), better = g[2] > 0)
}) |> ungroup() |> arrange(-left, type)
print(as.data.frame(r), row.names = FALSE)
g <- by_week(after - before, d$close); cat(sprintf("\nAll hours: gain %+.4f (%+.4f to %+.4f).\n", g[1], g[2], g[3]))
saveRDS(d, file.path(dir, "calibrated_forecasts.rds"))
