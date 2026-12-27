#!/usr/bin/env bash
# Makes one paper-trading decision. Runs from kalshi-paper.timer, 30 and 15 minutes before each hour.
# It has no Kalshi key and cannot place orders.
set -uo pipefail
cd "$(dirname "$0")"
for try in 1 2 3; do
  if timeout 80 Rscript research/model/predict.R; then
    [[ -n ${PAPER_PING_URL:-} ]] && curl -fsS -m 10 -o /dev/null "$PAPER_PING_URL"
    exit 0
  fi
  [[ $try -lt 3 ]] && sleep "${RETRY_WAIT:-20}"
done
echo "no decision this time"; exit 1
