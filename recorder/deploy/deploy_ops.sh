#!/usr/bin/env bash
# Installs alerts and archiving on the server: deploy/deploy_ops.sh <public-ip>
# Needs deploy/ops.env (see deploy/ops/ops.env.example). Does not restart the recorder.
set -euo pipefail
ip=${1:?usage: deploy_ops.sh <public-ip>}
cd "$(dirname "$0")"
[[ -s ops.env ]] || { echo "Create recorder/deploy/ops.env first (copy ops/ops.env.example)"; exit 1; }
if grep -qE 'your-|yourstorage' ops.env; then echo "ops.env still has placeholder values"; exit 1; fi
for v in HEALTH_PING_URL ARCHIVE_PING_URL STORAGE_ACCOUNT STORAGE_CONTAINER; do
  grep -qE "^$v=[^[:space:]]+$" ops.env || { echo "ops.env: $v is missing or has spaces"; exit 1; }
done
ssh_opts=(-i ~/.ssh/kalshi-recorder.pem)
host=azureuser@$ip
ssh "${ssh_opts[@]}" "$host" 'mkdir -p ~/recorder/ops ~/recorder/incoming_ops'
scp -q "${ssh_opts[@]}" ops/*.sh ops/*.service ops/*.timer ops.env "$host:recorder/incoming_ops/"
ssh "${ssh_opts[@]}" "$host" 'set -e; cd ~/recorder/incoming_ops
chmod 755 *.sh; chmod 600 ops.env
mv *.sh ../ops/; mv ops.env ../
sudo install -m 644 *.service *.timer /etc/systemd/system/; rm *.service *.timer
sudo systemctl daemon-reload
sudo systemctl enable --now kalshi-health.timer kalshi-archive.timer
echo "--- health"; sudo systemctl start kalshi-health; journalctl -u kalshi-health -n 8 --no-pager -o cat
echo "--- archive (the first run may take a few minutes)"; sudo systemctl start kalshi-archive || true
journalctl -u kalshi-archive -n 8 --no-pager -o cat
systemctl list-timers "kalshi-*" --no-pager'
