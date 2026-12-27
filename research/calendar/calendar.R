# Scheduled US releases that move BTC (plan Section 6.7, Decision 29): CPI and the jobs report at 8:30 ET, and FOMC
# decisions (statement at 2:00 ET, press conference at 2:30 ET). Dates are in releases.csv, each with the BLS or Fed
# page it came from. Add new dates as the agencies publish them; check.R compares them with BTC's reaction.
#   load_releases()      one row per release time, with `time` in seconds since 1970
calendar_file <- Sys.getenv("RELEASE_CALENDAR", file.path("research", "calendar", "releases.csv"))   # another file only for trials

load_releases <- function(file = calendar_file) {
  x <- read.csv(file, stringsAsFactors = FALSE, na.strings = "")
  x <- x[x$status != "cancelled" & !is.na(x$date), ]
  # Eastern time, so daylight saving is handled: 8:30 ET is 13:30 UTC in winter and 12:30 UTC in summer.
  x$time <- as.numeric(as.POSIXct(paste(x$date, x$time_et), format = "%Y-%m-%d %H:%M", tz = "America/New_York"))
  if (anyNA(x$time)) stop("unreadable date or time in ", file)
  x[order(x$time), ]
}

# The last scheduled release in the file. Past it, the calendar needs new dates.
calendar_end <- function(x = load_releases()) max(x$time)
