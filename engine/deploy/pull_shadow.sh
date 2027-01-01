#!/usr/bin/env bash
# Copies the shadow quoting results from the server: E9-M's to data/shadow_maker, E10-M's to data/shadow_favorite.
#   engine/deploy/pull_shadow.sh <public-ip>
# Then: Rscript research/maker/shadow_report.R                           (E9-M)
#       Rscript research/maker/shadow_report.R data/shadow_favorite     (E10-M)
set -euo pipefail
ip=${1:?usage: pull_shadow.sh <public-ip>}
root=$(cd "$(dirname "$0")/../.." && pwd)
for d in shadow_maker shadow_favorite; do
  mkdir -p "$root/data/$d"
  if ssh -i "$HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip" test -d "engine/data/$d"; then
    rsync -a -e "ssh -i $HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip:engine/data/$d/" "$root/data/$d/"
    ls -l "$root/data/$d"
  else
    echo "no engine/data/$d on the server yet"
  fi
done
