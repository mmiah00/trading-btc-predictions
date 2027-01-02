#!/usr/bin/env bash
# Installs or updates the engine on the server: engine/deploy/deploy.sh <public-ip>
#   kalshi-engine.service   prices every strike each second from its own feed of Kalshi's books and the relayed index,
#                           and writes ~/engine/data/engine_tape, always on
#   kalshi-shadow.timer     E9-M's and E10-M's shadow quoting on each settled hour, into ~/engine/data/shadow_maker and
#                           ~/engine/data/shadow_favorite (hourly)
#   kalshi_live             installed only, for the owner to run by hand: the cancel-latency probe (plan Decision 85)
#                           and the kill switch, with the engine's own trading key in ~/.kalshi-trade (Decision 88)
# Neither service sends orders. The engine signs its WebSocket with the recorder's read-only key (~/.kalshi) and,
# without --quote, uses only the real exchange's read-only address. Shadow quoting reads the recorder's files. Both
# read the forecast the dashboard's publisher makes (publisher/deploy/deploy.sh), and restart neither. The tape is copied to Azure by the
# recorder's archive job (recorder/deploy/deploy_ops.sh) and alerted on by its health check.
set -euo pipefail
ip=${1:?usage: deploy.sh <public-ip>}
cd "$(dirname "$0")/../.."
key=~/.ssh/kalshi-recorder.pem; host=azureuser@$ip

echo "--- building and testing the engine (without sanitizers, in engine/build-deploy)"
cmake -S engine -B engine/build-deploy -G Ninja -DSANITIZE=OFF >/dev/null
cmake --build engine/build-deploy
for t in "engine_tests research/calendar/releases.csv" pricing_tests shadow_tests market_feed_tests account_tests quoter_tests; do
  engine/build-deploy/$t > /dev/null 2>&1 || { engine/build-deploy/$t | grep -v '^ok'; exit 1; }
done
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
for b in kalshi_engine kalshi_shadow kalshi_live; do strip -o "$stage/$b" "engine/build-deploy/$b"; done
cp engine/deploy/kalshi-engine.service engine/deploy/kalshi-shadow.service engine/deploy/kalshi-shadow.timer "$stage/"

echo "--- copying"
ssh -i "$key" "$host" 'test -d ~/recorder/data/raw/kalshi_book -a -d ~/paper/data/publisher -a -s ~/.kalshi/key_id -a -s ~/.kalshi/private_key.pem ||
  { echo "The recorder, its Kalshi key or the publisher is not installed"; exit 1; }
mkdir -p ~/engine/incoming ~/engine/data/engine_tape'
scp -q -i "$key" "$stage"/* "$host:engine/incoming/"
ssh -i "$key" "$host" 'set -e
before() { systemctl show "$1" -p ActiveEnterTimestamp --value; }
recorder_before=$(before kalshi-recorder); publisher_before=$(before where-btc-publisher)
cd ~/engine
if ldd incoming/kalshi_engine incoming/kalshi_shadow incoming/kalshi_live | grep "not found"; then echo "a library is missing on the server"; exit 1; fi
install -m 755 incoming/kalshi_engine incoming/kalshi_shadow incoming/kalshi_live .
sudo install -m 644 incoming/kalshi-engine.service incoming/kalshi-shadow.service incoming/kalshi-shadow.timer /etc/systemd/system/
rm -r incoming
sudo systemctl daemon-reload
sudo systemctl enable --quiet kalshi-engine.service
since=$(date "+%Y-%m-%d %H:%M:%S")
sudo systemctl restart kalshi-engine.service
sleep 75   # its first summary comes at the start of a minute
journalctl -u kalshi-engine --since "$since" --no-pager -o cat | tail -6
systemctl is-active --quiet kalshi-engine || { echo "WARNING: the engine is not running"; exit 1; }
journalctl -u kalshi-engine --since "$since" --no-pager -o cat | grep -q "every wanted book trusted" ||
  { echo "WARNING: the engine feed never had every book trusted"; exit 1; }
part=$(find ~/engine/data/engine_tape -name "*.part" -mmin -1 | tail -1)
[[ -n $part ]] && echo "tape: $part, $(stat -c %s "$part") bytes so far" || { echo "WARNING: no tape being written"; exit 1; }

echo "--- shadow quoting: each settled hour not yet done (the first run catches up)"
sudo systemctl enable --quiet kalshi-shadow.timer
since=$(date "+%Y-%m-%d %H:%M:%S")
if ! sudo systemctl start kalshi-shadow.service; then journalctl -u kalshi-shadow --since "$since" --no-pager -o cat | tail -20; exit 1; fi
journalctl -u kalshi-shadow --since "$since" --no-pager -o cat | grep -v -e "^Starting " -e "^Finished " -e "Deactivated successfully" -e "Consumed " | tail -12
sudo systemctl start kalshi-shadow.timer
systemctl list-timers kalshi-shadow.timer --no-pager | head -2
[[ $recorder_before == "$(before kalshi-recorder)" && $publisher_before == "$(before where-btc-publisher)" ]] &&
  systemctl is-active --quiet kalshi-recorder && systemctl is-active --quiet where-btc-publisher &&
  echo "--- done; the recorder and the publisher kept running throughout" ||
  { echo "WARNING: the recorder or the publisher restarted or stopped; check them"; exit 1; }'
