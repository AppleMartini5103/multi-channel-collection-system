#!/usr/bin/env bash
# Generates the test videos the file video source reads: one file per channel, same content
# type (ffmpeg testsrc2), told apart by the file name.
#
#   tools/make_test_video.sh [channels] [seconds] [fps] [output_dir]
#
# Defaults: 4 channels, 600 seconds, 30 fps, tests/data/video
# Needs the ffmpeg command line tool on PATH.
set -euo pipefail

CHANNELS="${1:-4}"
SECONDS_LONG="${2:-600}"
FPS="${3:-30}"
OUTPUT_DIR="${4:-tests/data/video}"

if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "[ERROR] ffmpeg was not found on PATH" >&2
    exit 1
fi

mkdir -p "$OUTPUT_DIR"
for ((channel = 0; channel < CHANNELS; channel++)); do
    output="$OUTPUT_DIR/ch${channel}_1920x1080_${FPS}fps_${SECONDS_LONG}s.mp4"
    echo "[$((channel + 1))/$CHANNELS] $output"
    ffmpeg -hide_banner -loglevel error -y \
        -f lavfi -i "testsrc2=size=1920x1080:rate=${FPS}" \
        -t "$SECONDS_LONG" -c:v libx264 -preset veryfast -pix_fmt yuv420p \
        "$output"
done
echo "[OK] $CHANNELS files in $OUTPUT_DIR"
