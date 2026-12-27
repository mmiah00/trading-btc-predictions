#!/usr/bin/env bash
# Brings recordings up to date on this computer and checks them: research/coverage/update.sh <server-ip>
# Copies new finished files from the server (never deletes anything there), converts them to Parquet,
# and reports which hours are complete. Run at least once a week: the server keeps raw files for 21 days.
set -euo pipefail
ip=${1:?usage: research/coverage/update.sh <server-ip>}
cd "$(dirname "$0")/../.."
echo "--- copying new files from the server"
recorder/deploy/pull.sh "$ip" | tail -3
echo "--- converting to Parquet"
Rscript research/convert/convert.R | tail -5
echo "--- checking coverage"
Rscript research/coverage/coverage.R
