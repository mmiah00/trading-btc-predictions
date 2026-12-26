# Loads recorded data in R.
#   source("research/load.R")
#   library(dplyr)
#   open_data("trade") |> filter(date == "2026-12-26", exchange == "coinbase") |> collect()
open_data <- function(table, dir = file.path("data", "parquet")) {
  path <- file.path(dir, table)
  if (!dir.exists(path)) stop("no table '", table, "' in ", dir, ". Available: ",
                              paste(grep("^_", list.files(dir), invert = TRUE, value = TRUE), collapse = ", "))
  arrow::open_dataset(path, partitioning = arrow::hive_partition(date = arrow::string()))
}

# recv_ns and exchange_ns are integer nanoseconds. This gives a readable time, which is
# rounded to about a microsecond; subtract the integer columns to measure delays.
ns_to_time <- function(ns) as.POSIXct(suppressWarnings(as.numeric(bit64::as.integer64(ns))) / 1e9, origin = "1970-01-01", tz = "UTC")
