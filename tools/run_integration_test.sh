#!/usr/bin/env bash
# Integration test of the whole collector (assignment 3.7): runs the real executable on the
# sample video and the sample sensor file and checks what it stored and what it logged.
#
#   tools/run_integration_test.sh [seconds]        default 15
#
# Works in Git Bash on Windows and in a Linux shell. Needs only the built project; the sample
# data is in tests/data. With ffprobe on the PATH the stored video is decoded and counted too.
#
# Checks
#   1. the collector ends with exit code 0
#   2. every frame set was synchronized: locked == verified, and the worst offset is <= 2 ms
#   3. each channel has a new .h264 file per interval, and the index lists them
#   4. the sensor readings are in a new CSV file per interval, numbered on through the session
#   5. nothing was dropped by a queue
#   6. (ffprobe) the pictures decoded from a stored file are as many as the index says
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT" || exit 1

DURATION="${1:-15}"
SEGMENT_SECONDS=5
CHANNELS=4
TOLERANCE_US=2000

if [ -x build/collector.exe ]; then
    COLLECTOR=build/collector.exe
elif [ -x build/collector ]; then
    COLLECTOR=build/collector
else
    echo "[ERROR] the collector is not built. run build_project_window.bat or the Linux build first" >&2
    exit 2
fi

WORK="output/integration_test"
rm -rf "$WORK"
mkdir -p "$WORK"
CONFIG="$WORK/collector.json"
LOG="$WORK/collector.log"

cat > "$CONFIG" <<EOF
{
  "collector_id": "integration",
  "capture": {
    "fps": 30,
    "decoder_threads": 2,
    "channels": [
      { "type": "file", "path": "tests/data/video/sample_320x240_30fps_2s.mp4", "loop": true },
      { "type": "file", "path": "tests/data/video/sample_320x240_30fps_2s.avi", "loop": true },
      { "type": "file", "path": "tests/data/video/sample_320x240_30fps_2s.mp4", "loop": true },
      { "type": "file", "path": "tests/data/video/sample_320x240_30fps_2s.avi", "loop": true }
    ]
  },
  "encoder": { "preset": "veryfast" },
  "storage": { "output_dir": "$WORK", "segment_seconds": $SEGMENT_SECONDS },
  "sensor": { "type": "csv", "path": "tests/data/sensor/sample_sensor_10s.csv", "loop": true, "period_ms": 100 }
}
EOF

echo "running $COLLECTOR for $DURATION s (4 channels, segment $SEGMENT_SECONDS s) ..."
"$COLLECTOR" --config "$CONFIG" --duration "$DURATION" > "$LOG" 2>&1
EXIT_CODE=$?

FAILED=0
check() {
    if [ "$2" = ok ]; then
        echo "  [PASS] $1"
    else
        echo "  [FAIL] $1"
        FAILED=$((FAILED + 1))
    fi
}
# the number after key= in a log line; the key must not be the tail of a longer name
field() { sed -nE "s/.*[^a-z_]$2=([0-9]+).*/\1/p" <<< "$1"; }

echo "checks"
check "collector exit code is 0 (was $EXIT_CODE)" "$([ "$EXIT_CODE" -eq 0 ] && echo ok)"

SYNC="$(grep "sync verified=" "$LOG" | tail -1)"
VERIFIED="$(field "$SYNC" verified)"
LOCKED="$(field "$SYNC" locked)"
REJECTED="$(field "$SYNC" rejected)"
WORST="$(field "$SYNC" worst_offset_us)"
EXPECTED_SETS=$((DURATION * 30 * 9 / 10))
check "frame sets were verified: $VERIFIED (at least $EXPECTED_SETS expected)" \
    "$([ -n "$VERIFIED" ] && [ "$VERIFIED" -ge "$EXPECTED_SETS" ] && echo ok)"
check "every set is synchronized: locked=$LOCKED verified=$VERIFIED rejected=$REJECTED" \
    "$([ -n "$VERIFIED" ] && [ "$LOCKED" = "$VERIFIED" ] && [ "$REJECTED" = 0 ] && echo ok)"
check "worst offset between channels is $WORST us (limit $TOLERANCE_US us)" \
    "$([ -n "$WORST" ] && [ "$WORST" -le "$TOLERANCE_US" ] && echo ok)"

SESSION="$(ls -d "$WORK"/integration_* 2>/dev/null | head -1)"
check "session folder exists: ${SESSION:-none}" "$([ -n "$SESSION" ] && [ -d "$SESSION" ] && echo ok)"

EXPECTED_SEGMENTS=$((DURATION / SEGMENT_SECONDS))
for channel in $(seq 0 $((CHANNELS - 1))); do
    COUNT="$(ls "$SESSION"/ch"${channel}"_*.h264 2>/dev/null | wc -l)"
    check "channel $channel has $COUNT video files (at least $EXPECTED_SEGMENTS expected)" \
        "$([ "$COUNT" -ge "$EXPECTED_SEGMENTS" ] && echo ok)"
done

INDEX="$SESSION/index.csv"
INDEX_ROWS="$(($(wc -l < "$INDEX" 2>/dev/null || echo 1) - 1))"
VIDEO_FILES="$(ls "$SESSION"/ch*_*.h264 2>/dev/null | wc -l)"
check "index.csv lists every video file: rows=$INDEX_ROWS files=$VIDEO_FILES" \
    "$([ "$INDEX_ROWS" -gt 0 ] && [ "$INDEX_ROWS" -eq "$VIDEO_FILES" ] && echo ok)"
KEYFRAME_STARTS="$(tail -n +2 "$INDEX" | awk -F, '$9 == 1' | wc -l)"
check "every video file starts with a keyframe: $KEYFRAME_STARTS of $INDEX_ROWS" \
    "$([ "$KEYFRAME_STARTS" -eq "$INDEX_ROWS" ] && echo ok)"

SENSOR_FILES="$(ls "$SESSION"/sensor_*.csv 2>/dev/null | wc -l)"
check "sensor readings are split into $SENSOR_FILES files (at least $EXPECTED_SEGMENTS expected)" \
    "$([ "$SENSOR_FILES" -ge "$EXPECTED_SEGMENTS" ] && echo ok)"
SENSOR_ROWS="$(cat "$SESSION"/sensor_*.csv 2>/dev/null | grep -vc '^no,')"
EXPECTED_ROWS=$((DURATION * 10 * 9 / 10))
check "sensor rows: $SENSOR_ROWS (at least $EXPECTED_ROWS expected at 100 ms)" \
    "$([ "$SENSOR_ROWS" -ge "$EXPECTED_ROWS" ] && echo ok)"
# the numbers run on through the files without a gap: the last number equals the row count
LAST_NUMBER="$(cat "$SESSION"/sensor_*.csv 2>/dev/null | grep -v '^no,' | tail -1 | cut -d, -f1)"
check "sensor row numbers run on through the files: last=$LAST_NUMBER rows=$SENSOR_ROWS" \
    "$([ "$LAST_NUMBER" = "$SENSOR_ROWS" ] && echo ok)"
HEADERS="$(grep -c '^no,time,temperature,humidity,acceleration' "$SESSION"/sensor_*.csv 2>/dev/null | awk -F: '{s+=$NF} END{print s+0}')"
check "every sensor file has the header row: $HEADERS of $SENSOR_FILES" "$([ "$HEADERS" -eq "$SENSOR_FILES" ] && echo ok)"

QUEUES="$(grep "queues frame_size=" "$LOG" | tail -1)"
FRAME_DROPPED="$(field "$QUEUES" frame_dropped)"
PACKET_DROPPED="$(field "$QUEUES" packet_dropped)"
check "no queue dropped anything: frames=$FRAME_DROPPED packets=$PACKET_DROPPED" \
    "$([ "$FRAME_DROPPED" = 0 ] && [ "$PACKET_DROPPED" = 0 ] && echo ok)"

if command -v ffprobe > /dev/null 2>&1; then
    FIRST_ROW="$(sed -n 2p "$INDEX")"
    FILE="$(cut -d, -f3 <<< "$FIRST_ROW")"
    PACKETS="$(cut -d, -f6 <<< "$FIRST_ROW")"
    DECODED="$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$SESSION/$FILE" 2>/dev/null | tr -d '\r')"
    check "ffprobe decodes $DECODED pictures from $FILE, the index says $PACKETS" "$([ "$DECODED" = "$PACKETS" ] && echo ok)"
else
    echo "  [SKIP] ffprobe is not on the PATH: the stored video was not decoded"
fi

echo
if [ "$FAILED" -eq 0 ]; then
    echo "RESULT: PASS. log: $LOG, data: $SESSION"
    exit 0
fi
echo "RESULT: FAIL ($FAILED checks). log: $LOG"
exit 1
