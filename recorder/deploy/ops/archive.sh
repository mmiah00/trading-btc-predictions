#!/usr/bin/env bash
# Copies finished recorder files to Azure Blob Storage, then deletes local copies older than
# KEEP_DAYS. A file is deleted only after Azure confirms a copy with the same size and MD5.
# EXTRA_DIRS names other folders laid out the same way (the engine's tape), archived alongside:
# each file keeps its path below its folder, so those paths must not clash with the recorder's.
# Signs in as the server itself (managed identity), so no storage password is kept here.
set -uo pipefail
: "${STORAGE_ACCOUNT:?not set}" "${STORAGE_CONTAINER:?not set}"
RAW=${RAW_DIR:-$HOME/recorder/data/raw}
read -ra EXTRA <<<"${EXTRA_DIRS:-}"
STATE=${STATE_DIR:-$HOME/recorder/state}
KEEP_DAYS=${KEEP_DAYS:-7}
ENDPOINT=${BLOB_ENDPOINT:-https://$STORAGE_ACCOUNT.blob.core.windows.net}
IMDS=${IMDS_ENDPOINT:-http://169.254.169.254}
LEDGER=$STATE/archived.tsv   # path, size, md5 of files Azure has confirmed
mkdir -p "$STATE"; touch "$LEDGER"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

finish() {  # message, exit code
  echo "$1"
  if [[ -n ${ARCHIVE_PING_URL:-} ]]; then
    local url=$ARCHIVE_PING_URL
    (( $2 )) && url+=/fail
    curl -fsS -m 15 --retry 3 -o /dev/null --data-raw "$1" "$url" || echo "could not reach the alert service"
  fi
  exit "$2"
}

get_token() {
  curl -fsS -m 15 --retry 3 -H 'Metadata: true' \
    "$IMDS/metadata/identity/oauth2/token?api-version=2018-02-01&resource=https%3A%2F%2Fstorage.azure.com%2F" |
    sed -n 's/.*"access_token" *: *"\([^"]*\)".*/\1/p'
}
token=$(get_token)
[[ -n $token ]] || finish "archive: this server could not sign in to Azure" 1

blob() {  # curl arguments; the token goes through a config stream so it never shows in the process list
  curl -sS -K <(printf 'header = "Authorization: Bearer %s"\n' "$token") -H 'x-ms-version: 2021-12-02' \
    -H "x-ms-date: $(TZ=GMT LC_ALL=C date '+%a, %d %b %Y %H:%M:%S GMT')" "$@"
}
md5_of() { openssl dgst -md5 -binary "$1" | base64; }
confirmed() {  # relative path, size, md5: does Azure hold exactly this file?
  local h
  h=$(blob -m 30 --retry 3 -I "$ENDPOINT/$STORAGE_CONTAINER/$1" | tr -d '\r') || return 1
  [[ $(head -1 <<<"$h") == *" 200"* ]] &&
    [[ $(awk 'tolower($1) == "content-length:" {print $2}' <<<"$h") == "$2" ]] &&
    [[ $(awk 'tolower($1) == "content-md5:" {print $2}' <<<"$h") == "$3" ]]
}

declare -A done_size done_md5
while IFS=$'\t' read -r p s m; do done_size[$p]=$s; done_md5[$p]=$m; done < "$LEDGER"

uploaded=0 deleted=0 failed=0 first_error=
fail() { failed=$((failed + 1)); [[ -n $first_error ]] || first_error=$1; echo "ERROR $1"; }

# Finished files only: files still being written end in .part.
for root in "$RAW" "${EXTRA[@]}"; do
[[ -d $root ]] || continue
while IFS= read -r -d '' f; do
  rel=${f#"$root"/}
  size=$(stat -c %s "$f")
  [[ ${done_size[$rel]:-} == "$size" ]] && continue
  md5=$(md5_of "$f")
  # If-None-Match means an existing blob is never overwritten.
  code=$(blob -m 900 -o "$tmp/reply" -w '%{http_code}' -T "$f" -H 'x-ms-blob-type: BlockBlob' -H 'If-None-Match: *' \
    -H 'Content-Type: application/zstd' -H "Content-MD5: $md5" "$ENDPOINT/$STORAGE_CONTAINER/$rel")
  if [[ $code != 201 && $code != 409 && $code != 412 ]]; then
    fail "upload of $rel: HTTP $code $(sed -n 's/.*<Code>\([^<]*\)<.*/\1/p' "$tmp/reply" 2>/dev/null)"
    (( failed >= 5 )) && break   # something is broken; try again next hour
    continue
  fi
  if confirmed "$rel" "$size" "$md5"; then
    printf '%s\t%s\t%s\n' "$rel" "$size" "$md5" >> "$LEDGER"
    done_size[$rel]=$size; done_md5[$rel]=$md5
    (( code == 201 )) && uploaded=$((uploaded + 1))
  else
    fail "$rel: the copy in Azure does not match"
  fi
done < <(find "$root" -type f -name '*.jsonl.zst' -mmin +2 -print0 | sort -z)
(( failed >= 5 )) && break
done

# Delete old local copies, checking the file and Azure's copy again first.
for root in "$RAW" "${EXTRA[@]}"; do
[[ -d $root ]] || continue
while IFS= read -r -d '' f; do
  rel=${f#"$root"/}
  [[ -n ${done_md5[$rel]:-} ]] || continue
  if [[ $(md5_of "$f") == "${done_md5[$rel]}" ]] && confirmed "$rel" "$(stat -c %s "$f")" "${done_md5[$rel]}"; then
    rm -- "$f" && deleted=$((deleted + 1))
  else
    fail "$rel: kept, because Azure's copy could not be confirmed"
  fi
done < <(find "$root" -type f -name '*.jsonl.zst' -mmin "+$(( KEEP_DAYS * 1440 ))" -print0)
find "$root" -mindepth 2 -type d -empty -mtime +1 -delete 2>/dev/null
done

summary="archive: $uploaded uploaded, $deleted old local copies deleted, $failed failed"
(( failed )) && finish "$summary. First error: $first_error" 1
finish "$summary" 0
