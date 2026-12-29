#!/usr/bin/env bash
# Checks the recorder (and the engine, if installed) and reports to a dead man's switch (healthchecks.io). Runs every 2 minutes.
# A problem must appear in two checks in a row before it is reported. If this server dies, the
# check-ins stop and the outside service raises the alert.
set -uo pipefail
RAW=${RAW_DIR:-$HOME/recorder/data/raw}
STATE=${STATE_DIR:-$HOME/recorder/state}
MIN_FREE_GB=${MIN_FREE_GB:-8}
ENGINE_TAPE=${ENGINE_TAPE_DIR:-$HOME/engine/data/engine_tape}
mkdir -p "$STATE"
now=$(date +%s)
problems=()

systemctl is-active --quiet kalshi-recorder || problems+=("recorder service is not running")

restarts=$(systemctl show kalshi-recorder -p NRestarts --value 2>/dev/null); restarts=${restarts:-0}
before=$(cat "$STATE/restarts" 2>/dev/null || echo "$restarts")
echo "$restarts" > "$STATE/restarts"
# Hold the warning for 5 minutes so it outlasts the two-in-a-row rule.
(( restarts > before )) && echo "$now" > "$STATE/crashed_at"
crashed=$(cat "$STATE/crashed_at" 2>/dev/null || echo 0)
(( now - crashed < 300 )) && problems+=("recorder crashed and restarted")

# Kalshi pauses for maintenance on Thursdays, 03:00-05:00 New York time.
et=$(TZ=America/New_York date -d "@$now" '+%u %H%M')
maintenance=0
[[ ${et% *} == 4 && 10#${et#* } -ge 255 && 10#${et#* } -lt 515 ]] && maintenance=1

# Seconds without new data before a stream counts as stopped. Trades are left out because
# quiet spells are normal; each exchange's quotes prove its connection works.
while read -r stream limit; do
  [[ $stream == kalshi_* && $maintenance == 1 ]] && continue
  newest=$(find "$RAW/$stream" -name '*.part' -printf '%T@\n' 2>/dev/null | sort -n | tail -1)
  if [[ -z $newest ]]; then problems+=("$stream: no file being written")
  elif (( now - ${newest%.*} > limit )); then problems+=("$stream: no data for $(( (now - ${newest%.*}) / 60 )) min"); fi
done <<'LIST'
kalshi_book 180
kalshi_ticker 300
kalshi_index 120
kalshi_index_5hz 120
coinbase_book 180
kraken_bbo 300
bitstamp_book 300
gemini_bbo 300
cryptocom_book 300
bullish_bbo 300
lmax_book 300
LIST

# The engine (engine/deploy), once it is installed: it writes a tape line every second.
if systemctl is-enabled --quiet kalshi-engine 2>/dev/null; then
  if ! systemctl is-active --quiet kalshi-engine; then problems+=("engine service is not running")
  else
    newest=$(find "$ENGINE_TAPE" -name '*.part' -printf '%T@\n' 2>/dev/null | sort -n | tail -1)
    if [[ -z $newest ]]; then problems+=("engine: no tape being written")
    elif (( now - ${newest%.*} > 120 )); then problems+=("engine: no tape for $(( (now - ${newest%.*}) / 60 )) min"); fi
  fi
fi

# Shadow quoting (engine/deploy), once it is installed: its last hourly run must have worked.
if systemctl is-enabled --quiet kalshi-shadow.timer 2>/dev/null && systemctl is-failed --quiet kalshi-shadow.service; then
  problems+=("shadow quoting failed its last run")
fi

free_gb=$(( $(df --output=avail -B1 "$RAW" | tail -1) / 1000000000 ))
(( free_gb < MIN_FREE_GB )) && problems+=("only $free_gb GB of disk left")

track=$(chronyc -c tracking 2>/dev/null)
offset_ms=$(awk -F, '{o = $5 < 0 ? -$5 : $5; printf "%.3f", o * 1000}' <<<"$track")
if [[ -z $track || $(awk -F, '{print $NF}' <<<"$track") != Normal ]]; then problems+=("clock is not synced")
elif awk -v o="$offset_ms" 'BEGIN { exit !(o > 50) }'; then problems+=("clock is off by $offset_ms ms"); fi

if (( ${#problems[@]} )); then
  streak=$(( $(cat "$STATE/streak" 2>/dev/null || echo 0) + 1 ))
  body=$(printf '%s\n' "${problems[@]}")
else
  streak=0
  body="ok: $free_gb GB free, clock off by $offset_ms ms"
fi
echo "$streak" > "$STATE/streak"
echo "$body"

[[ -n ${HEALTH_PING_URL:-} ]] || { echo "HEALTH_PING_URL is not set, so nobody is alerted"; exit 0; }
url=$HEALTH_PING_URL
(( streak >= 2 )) && url+=/fail
curl -fsS -m 15 --retry 3 -o /dev/null --data-raw "$body" "$url" || echo "could not reach the alert service"
exit 0
