#!/usr/bin/env bash
# one long run of the collector on Linux with the status server and the broker up, sampled once a
# minute. the Linux counterpart of tools/soak.ps1.
#
#   bash tools/soak.sh curl 3600
#   bash tools/soak.sh httplib 3600
#
# start the containers first: docker compose --env-file docker/versions.env up -d
# the settings are those of config/collector.example.json with status.http_client changed.
# it writes docs/experiments/soak_<client>_linux_samples.csv and
# docs/experiments/run_soak_<client>_linux_<seconds>s.txt
set -u

CLIENT="${1:-httplib}"
SECONDS_TO_RUN="${2:-3600}"
case "$CLIENT" in
    httplib | curl) ;;
    *)
        echo "usage: bash tools/soak.sh <httplib|curl> [seconds]" >&2
        exit 2
        ;;
esac

WORK="output/soak_${CLIENT}_linux"
rm -rf "$WORK"
mkdir -p "$WORK"
CONFIG="$WORK/case.json"
sed -E "s#\"http_client\": \"[a-z]*\"#\"http_client\": \"$CLIENT\"#; s#\"output_dir\": \"[^\"]*\"#\"output_dir\": \"$WORK/out\"#" \
    config/collector.example.json > "$CONFIG"
if ! grep -q "\"http_client\": \"$CLIENT\"" "$CONFIG"; then
    echo "the configuration has no status.http_client to change" >&2
    exit 2
fi

SAMPLES="docs/experiments/soak_${CLIENT}_linux_samples.csv"
LOG="$WORK/run.txt"
echo "minute,resident_mb,virtual_mb,cpu_seconds,open_files,threads,status_http,status_state,status_locked" > "$SAMPLES"

./build/collector --config "$CONFIG" --duration "$SECONDS_TO_RUN" > "$LOG" 2> "$WORK/run.err" &
COLLECTOR=$!
TICKS_PER_SECOND="$(getconf CLK_TCK)"

# the value of one key of /proc/<pid>/status in MB, the file counts in kB
status_mb() {
    awk -v key="$1:" '$1 == key { printf "%d", $2 / 1024 }' "/proc/$COLLECTOR/status" 2>/dev/null
}

minute=0
while kill -0 "$COLLECTOR" 2>/dev/null; do
    # sleep in steps so that the end of the collector is seen within a second
    waited=0
    while [ "$waited" -lt 60 ] && kill -0 "$COLLECTOR" 2>/dev/null; do
        sleep 1
        waited=$((waited + 1))
    done
    kill -0 "$COLLECTOR" 2>/dev/null || break
    minute=$((minute + 1))
    # the collector is on its way out at the last minute: a sample there would show the shutdown
    [ $((minute * 60)) -ge "$SECONDS_TO_RUN" ] && break
    # fields 14 and 15 of stat are the user and system time in clock ticks. the name in field 2
    # has no blank ("collector"), so the fields can be counted by blanks
    cpu="$(awk -v ticks="$TICKS_PER_SECOND" '{ printf "%d", ($14 + $15) / ticks }' "/proc/$COLLECTOR/stat" 2>/dev/null)"
    files="$(ls "/proc/$COLLECTOR/fd" 2>/dev/null | wc -l)"
    threads="$(awk '$1 == "Threads:" { print $2 }' "/proc/$COLLECTOR/status" 2>/dev/null)"
    body="$(curl -s -m 5 -w '\n%{http_code}' http://127.0.0.1:8080/status 2>/dev/null)"
    code="$(printf '%s' "$body" | tail -n 1)"
    [ -n "$code" ] && [ "$code" != "000" ] || code="failed"
    state="$(printf '%s' "$body" | grep -o '"state": *"[a-z_]*"' | head -n 1 | sed -E 's/.*"([a-z_]*)"$/\1/')"
    locked="$(printf '%s' "$body" | grep -o '"locked": *[a-z]*' | head -n 1 | sed -E 's/.*: *//')"
    echo "$minute,$(status_mb VmRSS),$(status_mb VmSize),$cpu,$files,$threads,$code,$state,$locked" >> "$SAMPLES"
done
wait "$COLLECTOR"
echo "exit=$?"
cp "$LOG" "docs/experiments/run_soak_${CLIENT}_linux_${SECONDS_TO_RUN}s.txt"
echo "stored_files=$(find "$WORK/out" -type f | wc -l) stored_mb=$(du -sm "$WORK/out" | cut -f1)"
rm -rf "$WORK/out"
