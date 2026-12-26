#!/usr/bin/env bash
# Installs or updates the recorder on the server: deploy/deploy.sh <public-ip>
# The Kalshi key must already be in ~/.kalshi on the server.
set -euo pipefail
ip=${1:?usage: deploy.sh <public-ip>}
cd "$(dirname "$0")/.."
ssh_opts=(-i ~/.ssh/kalshi-recorder.pem)
host=azureuser@$ip
cmake -S . -B build -G Ninja >/dev/null
cmake --build build
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
for b in recorder verify; do strip -o "$stage/$b" "build/$b"; done
cp deploy/kalshi-recorder.service "$stage/"
ssh "${ssh_opts[@]}" "$host" 'test -s ~/.kalshi/private_key.pem -a -s ~/.kalshi/key_id || { echo "Kalshi key missing on server"; exit 1; }; mkdir -p ~/recorder/incoming'
scp "${ssh_opts[@]}" "$stage"/* "$host:recorder/incoming/"
ssh "${ssh_opts[@]}" "$host" 'set -e; cd ~/recorder
mv incoming/recorder incoming/verify .
sudo install -m 644 incoming/kalshi-recorder.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable kalshi-recorder
sudo systemctl restart kalshi-recorder
sleep 15; journalctl -u kalshi-recorder -n 15 --no-pager'
