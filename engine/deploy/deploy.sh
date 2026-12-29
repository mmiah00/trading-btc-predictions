#!/usr/bin/env bash
# Installs or updates the engine's pricing and model tape on the server: engine/deploy/deploy.sh <public-ip>
#   kalshi-engine.service   prices every strike each second and writes ~/engine/data/engine_tape, always on
# It holds no key and sends no orders. It reads the recorder's files and the forecast the dashboard's publisher
# makes (publisher/deploy/deploy.sh), and doesn't restart either. The tape is copied to Azure by the recorder's
# archive job (recorder/deploy/deploy_ops.sh) and alerted on by its health check.
set -euo pipefail
ip=${1:?usage: deploy.sh <public-ip>}
cd "$(dirname "$0")/../.."
key=~/.ssh/kalshi-recorder.pem; host=azureuser@$ip

echo "--- building and testing the engine (without sanitizers, in engine/build-deploy)"
cmake -S engine -B engine/build-deploy -G Ninja -DSANITIZE=OFF >/dev/null
cmake --build engine/build-deploy
for t in "engine_tests research/calendar/releases.csv" pricing_tests; do
  engine/build-deploy/$t > /dev/null 2>&1 || { engine/build-deploy/$t | grep -v '^ok'; exit 1; }
done
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
strip -o "$stage/kalshi_engine" engine/build-deploy/kalshi_engine
cp engine/deploy/kalshi-engine.service "$stage/"

echo "--- copying"
ssh -i "$key" "$host" 'test -d ~/recorder/data/raw/kalshi_book -a -d ~/paper/data/publisher ||
  { echo "The recorder or the publisher is not installed"; exit 1; }
mkdir -p ~/engine/incoming ~/engine/data/engine_tape'
scp -q -i "$key" "$stage"/* "$host:engine/incoming/"
ssh -i "$key" "$host" 'set -e
before() { systemctl show "$1" -p ActiveEnterTimestamp --value; }
recorder_before=$(before kalshi-recorder); publisher_before=$(before where-btc-publisher)
cd ~/engine
if ldd incoming/kalshi_engine | grep "not found"; then echo "a library is missing on the server"; exit 1; fi
install -m 755 incoming/kalshi_engine .
sudo install -m 644 incoming/kalshi-engine.service /etc/systemd/system/
rm -r incoming
sudo systemctl daemon-reload
sudo systemctl enable --quiet kalshi-engine.service
since=$(date "+%Y-%m-%d %H:%M:%S")
sudo systemctl restart kalshi-engine.service
sleep 75   # its first summary comes at the start of a minute
journalctl -u kalshi-engine --since "$since" --no-pager -o cat | tail -6
systemctl is-active --quiet kalshi-engine || { echo "WARNING: the engine is not running"; exit 1; }
part=$(find ~/engine/data/engine_tape -name "*.part" -mmin -1 | tail -1)
[[ -n $part ]] && echo "tape: $part, $(stat -c %s "$part") bytes so far" || { echo "WARNING: no tape being written"; exit 1; }
[[ $recorder_before == "$(before kalshi-recorder)" && $publisher_before == "$(before where-btc-publisher)" ]] &&
  systemctl is-active --quiet kalshi-recorder && systemctl is-active --quiet where-btc-publisher &&
  echo "--- done; the recorder and the publisher kept running throughout" ||
  { echo "WARNING: the recorder or the publisher restarted or stopped; check them"; exit 1; }'
