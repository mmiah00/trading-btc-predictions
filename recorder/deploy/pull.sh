#!/usr/bin/env bash
# Copies finished files from the server to data/raw: deploy/pull.sh <public-ip>
# Never deletes anything on the server.
set -euo pipefail
ip=${1:?usage: pull.sh <public-ip>}
root=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$root/data/raw"
rsync -av --exclude='*.part' -e "ssh -i $HOME/.ssh/kalshi-recorder.pem" "azureuser@$ip:recorder/data/raw/" "$root/data/raw/"
