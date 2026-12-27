#!/usr/bin/env bash
# Generates the test videos the file video source reads: one file per channel, same content
# type (ffmpeg testsrc2), told apart by the file name.
#
#   tools/make_test_video.sh [channels] [seconds] [fps] [output_dir] [source_video] [size]
#
# Defaults: 4 channels, 600 seconds, 30 fps, tests/data/video, no source video, 1920x1080
# With source_video the files are made from that recording instead of the test pattern: it is
# scaled to the size, brought to the frame rate, and repeated until the length is reached.
# Each channel starts one second further into the recording, so the channels differ.
# The size is WIDTHxHEIGHT, for example 3840x2160, and it is part of the file names.
# Needs the ffmpeg command line tool on PATH.
set -euo pipefail

CHANNELS="${1:-4}"
SECONDS_LONG="${2:-600}"
FPS="${3:-30}"
OUTPUT_DIR="${4:-tests/data/video}"
SOURCE_VIDEO="${5:-}"
SIZE="${6:-1920x1080}"

if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "[ERROR] ffmpeg was not found on PATH" >&2
    exit 1
fi
if [ -n "$SOURCE_VIDEO" ] && [ ! -f "$SOURCE_VIDEO" ]; then
    echo "[ERROR] the source video was not found: $SOURCE_VIDEO" >&2
    exit 1
fi

if ! [[ "$SIZE" =~ ^[1-9][0-9]*x[1-9][0-9]*$ ]]; then
    echo "[ERROR] the size must be WIDTHxHEIGHT: $SIZE" >&2
    exit 1
fi
WIDTH="${SIZE%x*}"
HEIGHT="${SIZE#*x}"

mkdir -p "$OUTPUT_DIR"
for ((channel = 0; channel < CHANNELS; channel++)); do
    output="$OUTPUT_DIR/ch${channel}_${SIZE}_${FPS}fps_${SECONDS_LONG}s.mp4"
    echo "[$((channel + 1))/$CHANNELS] $output"
    if [ -n "$SOURCE_VIDEO" ]; then
        ffmpeg -hide_banner -loglevel error -y \
            -stream_loop -1 -ss "$channel" -i "$SOURCE_VIDEO" \
            -vf "scale=${WIDTH}:${HEIGHT},fps=${FPS}" -an \
            -t "$SECONDS_LONG" -c:v libx264 -preset veryfast -pix_fmt yuv420p \
            "$output"
    else
        ffmpeg -hide_banner -loglevel error -y \
            -f lavfi -i "testsrc2=size=${SIZE}:rate=${FPS}" \
            -t "$SECONDS_LONG" -c:v libx264 -preset veryfast -pix_fmt yuv420p \
            "$output"
    fi
done
echo "[OK] $CHANNELS files in $OUTPUT_DIR"
