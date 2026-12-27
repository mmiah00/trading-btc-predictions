#!/usr/bin/env bash
# Copies the server's paper trades here and scores them: research/model/deploy/results.sh <public-ip>
set -euo pipefail
ip=${1:?usage: results.sh <public-ip>}
cd "$(dirname "$0")/../../.."
mkdir -p data
if ! ssh -i "$HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip" 'test -s ~/paper/data/paper_trades.csv'; then
  echo "No decisions saved yet. They are made 30 and 15 minutes before each hour."; exit 0
fi
rsync -a -e "ssh -i $HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip:paper/data/paper_trades.csv" data/server_paper_trades.csv
Rscript research/model/predict.R score data/server_paper_trades.csv
