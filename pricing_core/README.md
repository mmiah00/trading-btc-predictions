# Pricing core v0

Turns the index, volatility, and time left into a settlement distribution and a probability for each strike (`docs/COMPLETE-PLAN.md`, Section 6.2). It is a header-only C++20 library, so the live engine and R run the same code.

- `include/pricing_core/pricing.hpp`: settlement mean and spread, normal and Student-t shapes, strike probabilities
- `include/pricing_core/ewma.hpp`: EWMA volatility, the first benchmark forecaster
- `rpkg/`: the R package `pricingcore`

## Use from R

From the project root:

```bash
Rscript -e 'install.packages(c("Rcpp", "testthat"))'   # once
R CMD INSTALL pricing_core/rpkg                        # after any change to the C++ code
```

```r
library(pricingcore)
# 30 minutes left, 45% annual volatility
price_ladder(spot = 49500, tau = 1800, var_per_sec = vol_to_var(0.45), strikes = seq(49000, 50000, 100))
```

`settlement_dist()` and `prob_above()` do the same for many moments at once.

## Conventions

- `tau` is seconds to the close, and may be fractional. Variance is per second.
- `last_print_offset` sets which 60 prints are averaged: `1` (default) for T-60 to T-1, `0` for T-59 to T. The plan assumed 0; the first settlement checked matched 1. Confirm with `research/settlement_window.R`.
- Inside the final minute, pass the prints received so far as `sum_obs` and `n_obs`.
- A missing input gives `NA`. An impossible one stops with an error.

Tests: `Rscript -e 'testthat::test_dir("pricing_core/rpkg/tests/testthat", package = "pricingcore")'`
