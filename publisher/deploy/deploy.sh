#!/usr/bin/env bash
# Installs or updates the dashboard's publishers on the server: publisher/deploy/deploy.sh <public-ip>
#   where-btc-publisher.service   the live publisher (C++), always on
#   where-btc-forecast.timer      the model's forecast for it, every 5 minutes (publisher/forecast.R)
#   where-btc-reports.timer       the paper record, signals and calibration, twice an hour (publisher/reports.R)
# Needs paper trading installed (research/model/deploy/deploy.sh) and dashboard/.preview.env filled in. It doesn't
# restart the recorder or paper trading, and changes none of the files they use. Right after `npm run deploy`, wait a
# minute first: until Cloudflare has the new Worker everywhere, the reports upload can meet the old one.
set -euo pipefail
ip=${1:?usage: deploy.sh <public-ip>}
cd "$(dirname "$0")/../.."
key=~/.ssh/kalshi-recorder.pem; host=azureuser@$ip
envf=dashboard/.preview.env
for k in RELAY_URL PUBLISH_TOKEN CF_ACCESS_CLIENT_ID CF_ACCESS_CLIENT_SECRET; do
  grep -Eq "^$k=.+" "$envf" 2>/dev/null || { echo "$envf needs $k (dashboard/README.md, \"The private preview\")"; exit 1; }
done

echo "--- building and testing the publisher"
cmake -S publisher/live -B publisher/live/build -G Ninja >/dev/null
cmake --build publisher/live/build
publisher/live/build/publisher_tests > /dev/null 2>&1 || { publisher/live/build/publisher_tests | grep -v '^ok'; exit 1; }
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
strip -o "$stage/where_btc_publisher" publisher/live/build/where_btc_publisher
cp publisher/functions.R publisher/forecast.R publisher/reports.R publisher/deploy/where-btc-*.service publisher/deploy/where-btc-*.timer "$stage/"
# Only the four settings the server needs, readable by its user alone.
(umask 077; grep -E '^(RELAY_URL|PUBLISH_TOKEN|CF_ACCESS_CLIENT_ID|CF_ACCESS_CLIENT_SECRET)=' "$envf" > "$stage/publisher.env")

echo "--- copying"
ssh -i "$key" "$host" 'test -s ~/paper/data/history/model.rds -a -f ~/paper/research/model/functions.R ||
  { echo "Paper trading is not installed; run research/model/deploy/deploy.sh first"; exit 1; }
mkdir -p -m 700 ~/publisher/incoming; chmod 700 ~/publisher'
scp -q -i "$key" "$stage"/* "$host:publisher/incoming/"
ssh -i "$key" "$host" 'set -e
recorder_before=$(systemctl show kalshi-recorder -p ActiveEnterTimestamp --value)
cd ~/publisher
install -m 755 incoming/where_btc_publisher .
install -m 600 incoming/publisher.env .
mkdir -p ~/paper/publisher ~/paper/data/publisher
install -m 644 incoming/functions.R incoming/forecast.R incoming/reports.R ~/paper/publisher/
sudo install -m 644 incoming/where-btc-*.service incoming/where-btc-*.timer /etc/systemd/system/
rm -r incoming
sudo systemctl daemon-reload

# Each job once now, as the timers will run it (it waits if paper trading is deciding).
for job in forecast reports; do
  echo "--- $job"
  since=$(date "+%Y-%m-%d %H:%M:%S")
  if ! sudo systemctl start where-btc-$job.service; then journalctl -u where-btc-$job --since "$since" --no-pager -o cat | tail -20; exit 1; fi
  journalctl -u where-btc-$job --since "$since" --no-pager -o cat | grep -v -e "^Starting " -e "^Finished " -e "Deactivated successfully" -e "Consumed " || true
done

echo "--- the live publisher"
sudo systemctl enable --quiet where-btc-publisher.service where-btc-forecast.timer where-btc-reports.timer
sudo systemctl restart where-btc-publisher.service
sudo systemctl start where-btc-forecast.timer where-btc-reports.timer
sleep 15
journalctl -u where-btc-publisher -n 6 --no-pager -o cat
systemctl is-active --quiet where-btc-publisher || { echo "WARNING: the publisher is not running"; exit 1; }
systemctl list-timers "where-btc-*" --no-pager | head -3
[[ $recorder_before == "$(systemctl show kalshi-recorder -p ActiveEnterTimestamp --value)" ]] && systemctl is-active --quiet kalshi-recorder &&
  echo "--- done; the recorder kept running throughout" || { echo "WARNING: the recorder restarted or stopped; check it"; exit 1; }'
