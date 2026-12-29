#!/usr/bin/env Rscript
# The dashboard's reports (dashboard-build-plan.md, milestone 7). Runs every hour on the server, a few minutes after
# settlement (where-btc-reports.timer), and writes to <state>:
#   signals.json      the past day's settled paper trades; the live publisher sends them to the page every minute
#   portfolio.json    the paper record, rebuilt and uploaded every hour (the live record stays empty until real money)
#   calibration.json  how the model's forecasts did, rebuilt and uploaded once a day, after the New York day ends
# Only settled events count, so nothing open is ever shown. Uploads go through the Worker, which checks each file
# against the data contract before saving it.
#   Rscript publisher/reports.R                 build and upload
#   Rscript publisher/reports.R --no-upload     build only, to look at the files
Sys.umask("077")   # curl reads the upload secrets from a temporary file; keep it private
source("research/history/sources.R"); source("research/model/functions.R"); source("publisher/functions.R")
p <- publisher_settings; state <- p$state
upload <- !"--no-upload" %in% commandArgs(trailingOnly = TRUE)
at <- Sys.getenv("REPORTS_NOW")
now <- if (nzchar(at)) as.numeric(as.POSIXct(at, format = "%Y-%m-%dT%H:%M:%SZ", tz = "UTC")) else as.numeric(Sys.time())
dir.create(state, showWarnings = FALSE, recursive = TRUE)

paper <- paper_trades(p$paper_log)
if (is.null(paper)) paper <- data.frame(made = numeric(), event = character(), close = numeric(), center = numeric(), width = numeric(),
                                        side = character(), strike = numeric(), cost = numeric(), contracts = numeric(), nu = numeric())
log_file <- file.path(state, "forecast_log.csv")
flog <- if (file.exists(log_file)) read.csv(log_file, stringsAsFactors = FALSE) else data.frame(event = character(), close = numeric())
values <- settlement_values(c(paper$event, flog$event), c(paper$close, flog$close), file.path(state, "settlements.csv"), now)

scored <- score_trades(paper, values)
through <- settled_through(paper, scored, now)
if (through < floor(now / 3600) * 3600 - 3 * 3600) cat(sprintf("Kalshi hasn't published some settlement values; the record stops at %s.\n", iso_z(through)))
write_atomic(to_json(signals(scored, through, now)), file.path(state, "signals.json"))
pf <- portfolio(scored, through, now)
write_atomic(to_json(pf), file.path(state, "portfolio.json"))
if (upload) upload_report("portfolio.json", file.path(state, "portfolio.json"))
net_usd <- sum(scored$dollars[scored$close <= through])   # for this log only: the page gets percentages
cat(sprintf("Paper record through %s: %d events, %s$%.2f (%+.2f%% of the bankroll).\n", iso_z(through), pf$paper$summary$events,
            if (net_usd < 0) "-" else "+", abs(net_usd), pf$paper$summary$netPct))

# Calibration once per New York day, scored on the forecasts settled before the day began.
cal_file <- file.path(state, "calibration.json")
made_on <- if (file.exists(cal_file)) ny_date(as.POSIXct(jsonlite::fromJSON(cal_file)$generatedAt, format = "%Y-%m-%dT%H:%M:%SZ", tz = "UTC")) else ""
if (made_on != ny_date(now)) {
  day_start <- as.numeric(as.POSIXct(paste(ny_date(now), "00:00:00"), tz = "America/New_York"))
  cal <- calibration(flog, values, min(through, day_start), now)
  write_atomic(to_json(cal), paste0(cal_file, ".new"))
  if (upload) upload_report("calibration.json", paste0(cal_file, ".new"))
  file.rename(paste0(cal_file, ".new"), cal_file)   # only once uploaded, so a failed upload is tried again next hour
  cat(sprintf("Calibration: %d forecasts on %d settled hours.\n", cal$forecasts, cal$events))
}
