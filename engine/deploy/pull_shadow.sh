#!/usr/bin/env bash
# Copies E9-M's shadow quoting results from the server to data/shadow_maker: engine/deploy/pull_shadow.sh <public-ip>
# Then: Rscript research/maker/shadow_report.R
set -euo pipefail
ip=${1:?usage: pull_shadow.sh <public-ip>}
root=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$root/data/shadow_maker"
rsync -a -e "ssh -i $HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip:engine/data/shadow_maker/" "$root/data/shadow_maker/"
ls -l "$root/data/shadow_maker"
