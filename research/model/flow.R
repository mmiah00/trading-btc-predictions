#!/usr/bin/env Rscript
# E7, round 2: does buying and selling pressure on Coinbase predict the last 15 minutes before settlement?
#   Rscript research/model/flow.R [folder]
suppressMessages(library(glmnet)); source("research/model/functions.R"); source("research/model/flow_functions.R"); o <- model_settings; fo <- flow_settings
args <- commandArgs(trailingOnly = TRUE); dir <- if (length(args)) args[1] else file.path("data", "history")
m <- load_minutes(dir); m <- m[m$start < as.numeric(as.POSIXct(o$holdout, tz = "UTC")), ]
f <- bind_rows(lapply(list.files(file.path(dir, "coinbase_flow"), "^group.*parquet$", full.names = TRUE), arrow::read_parquet))
d <- readRDS(file.path(dir, "volatility_forecasts.rds")) |> filter(left == fo$left, close %in% f$close); d$var <- d[[o$vol]]
usual <- setNames(window_sum(cums(m$cb_volume), d$now, 1440) / 1440 * fo$minutes, d$close)
d <- d |> inner_join(flow_inputs(f, usual), by = "close") |> arrange(close); inputs <- c("balance_1", "balance_5", "net_5", "large_5")
d <- d[complete.cases(d[, inputs]), ]
# The downloaded trades must add up to the candle volume for the same minutes.
v <- f |> group_by(close) |> summarise(v = sum(bought + sold)); v <- v[match(d$close, v$close), ]$v; cv <- window_sum(cums(m$cb_volume), d$now, fo$minutes)
traded <- cv > 0   # an hour with no Coinbase trades at all has nothing to compare
cat(sprintf("%d hours, %s to %s. Trade volume matches candles within 1%% in %.1f%% of the %d with trades.\n", nrow(d), as.Date(as.POSIXct(min(d$close), tz = "UTC")), as.Date(as.POSIXct(max(d$close), tz = "UTC")),
            100 * mean(abs(v[traded] / cv[traded] - 1) < .01), sum(traded)))

z <- log(d$settle / d$spot) / sqrt(d$var); late <- log(d$settle / m$price[d$now + 1]) / sqrt(d$var)
base <- shifted_score(d, 0); x <- as.matrix(d[, inputs]); block <- ceiling(5 * seq_len(nrow(d)) / nrow(d))
# Time is cut into five blocks. Each of the last four is predicted from the blocks before it.
walk <- function(columns) {
  s <- rep(NA_real_, nrow(d)); y <- pmin(pmax(z, -4), 4)
  for (b in 2:5) { tr <- which(block < b); te <- which(block == b); X <- x[, columns, drop = FALSE]
    if (length(columns) == 1) s[te] <- drop(cbind(1, X[te, ]) %*% coef(lm(y[tr] ~ X[tr, ])))
    else { # The penalty is the one with the best settlement score inside the training period, in time order.
      folds <- ceiling(5 * seq_along(tr) / length(tr)); full <- glmnet(X[tr, ], y[tr], alpha = 0)
      score <- rowMeans(sapply(1:5, function(k) { i <- tr[folds != k]; j <- tr[folds == k]; p <- predict(glmnet(X[i, ], y[i], alpha = 0, lambda = full$lambda), X[j, ], s = full$lambda)
        apply(p, 2, function(q) mean(shifted_score(d[j, ], pmin(pmax(q, -o$max_shift), o$max_shift)))) }))
      s[te] <- drop(predict(full, X[te, ], s = full$lambda[which.max(score)])) } }
  pmin(pmax(s, -o$max_shift), o$max_shift)
}
r <- bind_rows(lapply(c(as.list(inputs), list(inputs)), function(cc) { s <- walk(cc); k <- !is.na(s); g <- by_week((shifted_score(d, s) - base)[k], d$close[k])
  tibble(input = if (length(cc) > 1) "all four" else cc, tested = sum(k), score_gain = sprintf("%+.5f (%+.5f to %+.5f)", g[1], g[2], g[3]), passes = g[2] > 0,
         right_way = sprintf("%.1f%%", 100 * mean(sign(s[k]) == sign(z[k]))), corr = round(cor(s[k], z[k]), 3), typical_shift = round(mean(abs(s[k])), 3)) }))
cat("\nPredicting later hours from earlier ones, against \"BTC stays where it is\". passes: the whole 95% interval is above 0.\n"); print(as.data.frame(r), row.names = FALSE)
noise <- 1.96 / sqrt(nrow(d))
cat("\nPlain correlation of each input with the coming move, all hours. Beyond +/-", round(noise, 3), "is more than luck for one input.\none_min_late: the same when the move is measured from a minute later.\n")
print(data.frame(input = inputs, corr = round(cor(x, z)[, 1], 3), one_min_late = round(cor(x, late, use = "complete.obs")[, 1], 3), last_minutes = round(cor(x, log(d$spot / m$price[d$now - fo$minutes]) / sqrt(d$var), use = "complete.obs")[, 1], 3)), row.names = FALSE)
cat("last_minutes: correlation with the move that already happened. It should be clearly positive, which shows the buy and sell sides are read correctly.\n")
