#!/usr/bin/env bash
# Installs hourly paper trading on the server, or updates it: research/model/deploy/deploy.sh <public-ip>
# Needs data/history/model.rds (from research/model/fit.R). Does not touch the recorder.
set -euo pipefail
ip=${1:?usage: deploy.sh <public-ip>}
cd "$(dirname "$0")/../../.."
[[ -s data/history/model.rds ]] || { echo "Run research/model/fit.R first"; exit 1; }
key=~/.ssh/kalshi-recorder.pem; host=azureuser@$ip
files=(research/history/sources.R research/history/history.R research/volatility/functions.R research/fees.R research/model/functions.R
       research/model/predict.R research/calendar/calendar.R research/calendar/releases.csv research/nowcast/live.R data/history/model.rds pricing_core/include pricing_core/rpkg)
echo "--- copying files"
ssh -i "$key" "$host" 'mkdir -p ~/paper/incoming'
rsync -aR --delete --exclude='*.o' --exclude='*.so' --exclude=tests -e "ssh -i $key" "${files[@]}" "$host:paper/incoming/"
rsync -a -e "ssh -i $key" research/model/deploy/paper.sh research/model/deploy/kalshi-paper.{service,timer} "$host:paper/incoming/"
ssh -i "$key" "$host" 'set -e
recorder_before=$(systemctl show kalshi-recorder -p ActiveEnterTimestamp --value)
if ! Rscript -e "library(dplyr); library(jsonlite); library(Rcpp)" >/dev/null 2>&1 || ! command -v g++ >/dev/null || ! command -v make >/dev/null; then
  echo "--- installing R (once, a few minutes)"
  # NEEDRESTART_SUSPEND stops Ubuntu from restarting other services, such as the recorder.
  sudo apt-get update -qq
  sudo NEEDRESTART_SUSPEND=1 DEBIAN_FRONTEND=noninteractive nice apt-get install -y -qq --no-install-recommends r-base-core r-cran-dplyr r-cran-jsonlite r-cran-rcpp g++ make >/dev/null
fi
sudo systemctl stop kalshi-paper.timer 2>/dev/null || true
cd ~/paper; chmod 755 incoming/paper.sh
rsync -a incoming/research incoming/pricing_core incoming/paper.sh . ; mkdir -p data/history; cp incoming/data/history/model.rds data/history/
echo "--- building the pricing package"
export R_LIBS_USER=$(Rscript -e "cat(Sys.getenv(\"R_LIBS_USER\"))"); mkdir -p "$R_LIBS_USER"
nice R CMD INSTALL --no-docs --no-test-load -l "$R_LIBS_USER" pricing_core/rpkg > build.log 2>&1 || { tail -20 build.log; exit 1; }
sudo install -m 644 incoming/kalshi-paper.service incoming/kalshi-paper.timer /etc/systemd/system/
rm -r incoming
sudo systemctl daemon-reload
echo "--- trial run (not saved)"
m=$((10#$(date +%M)))
if (( m >= 1 && m <= 53 )); then PAPER_LOG=/tmp/paper_trial.csv RETRY_WAIT=5 ./paper.sh; rm -f /tmp/paper_trial.csv
else echo "skipped: too close to the hour"; Rscript -e "library(pricingcore); cat(\"pricing package works\n\")"; fi
sudo systemctl enable --now kalshi-paper.timer
systemctl list-timers kalshi-paper.timer --no-pager
[[ $recorder_before == "$(systemctl show kalshi-recorder -p ActiveEnterTimestamp --value)" ]] && systemctl is-active --quiet kalshi-recorder && echo "--- done; the recorder kept running throughout" || { echo "WARNING: the recorder restarted or stopped; check it"; exit 1; }'
