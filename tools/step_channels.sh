#!/usr/bin/env bash
# Runs the collector on four file inputs and makes 1, 2, 3 and 4 of them the given picture size
# in turn, to see from which count the machine no longer keeps up. The other channels stay
# 1920x1080, because the collector takes three or four channels and no fewer.
#
#   tools/step_channels.sh <video_dir> <size> [seconds] [decoder_threads] [preset] [video_seconds] [queue_backend]
#
# Defaults: 60 seconds for each run, the decoder threads, the preset and the queue backend of
# config/collector.example.json, videos of 60 seconds. An argument given as "" keeps its default.
# The videos are those of tools/make_test_video.sh: <video_dir>/ch<N>_<size>_30fps_<video_seconds>s.mp4
# The 1920x1080 videos of the other channels are read from output/testvideo, or from the folder
# STEP_BASE_DIR names.
# One row for each run goes to docs/experiments/step_channels_<system>.csv. With STEP_SYSTEM_NAME
# the system part of the file name is that name instead of windows or linux.
# STEP_COLLECTOR names another collector binary than build/collector, to compare two builds.
# STEP_ENCODER_THREADS sets encoder.threads; without it the value of the example file stays.
# STEP_TICK_WAIT sets capture.tick_wait (spin or sleep); without it the value of the example file stays.
# STEP_ONLY_CHANNELS runs one count of channels of the size instead of 1 to 4.
# The log of each run stays in output/step.
# Run it from the root of the repository, with nothing else working on the machine. The settings
# it does not change are those of config/collector.example.json.
set -u

VIDEO_DIR="${1:-}"
SIZE="${2:-}"
SECONDS_PER_RUN="${3:-60}"
DECODER_THREADS="${4:-}"
PRESET="${5:-}"
VIDEO_SECONDS="${6:-60}"
QUEUE_BACKEND="${7:-}"

if [ -z "$VIDEO_DIR" ] || [ -z "$SIZE" ]; then
    echo "usage: tools/step_channels.sh <video_dir> <size> [seconds] [decoder_threads] [preset] [video_seconds] [queue_backend]" >&2
    exit 2
fi

case "$(uname -s)" in
    Linux*) SYSTEM=linux; SUFFIX="" ;;
    *) SYSTEM=windows; SUFFIX=".exe" ;;
esac

COLLECTOR="${STEP_COLLECTOR:-build/collector${SUFFIX}}"
ENCODER_THREADS="${STEP_ENCODER_THREADS:-}"
TICK_WAIT="${STEP_TICK_WAIT:-}"
WORK="output/step"
CSV="docs/experiments/step_channels_${STEP_SYSTEM_NAME:-$SYSTEM}.csv"
EXAMPLE="config/collector.example.json"
BASE_DIR="${STEP_BASE_DIR:-output/testvideo}"
BASE_SIZE="1920x1080"
MAX_CHANNELS=4

if [ ! -x "$COLLECTOR" ]; then
    echo "[ERROR] the collector was not found: $COLLECTOR" >&2
    exit 1
fi
for ((channel = 0; channel < MAX_CHANNELS; channel++)); do
    for video in "$VIDEO_DIR/ch${channel}_${SIZE}_30fps_${VIDEO_SECONDS}s.mp4" \
        "$BASE_DIR/ch${channel}_${BASE_SIZE}_30fps_${VIDEO_SECONDS}s.mp4"; do
        if [ ! -f "$video" ]; then
            echo "[ERROR] the video was not found: $video" >&2
            exit 1
        fi
    done
done

# the value the example file gives to a key that appears once in it
example_value() {
    grep -o "\"$1\": [^,]*" "$EXAMPLE" | head -1 | sed -E 's/^[^:]*: //; s/"//g'
}

[ -z "$DECODER_THREADS" ] && DECODER_THREADS="$(example_value decoder_threads)"
[ -z "$PRESET" ] && PRESET="$(example_value preset)"
# "backend" appears twice in the example file: the encoder's and the queue's. the queue's is the last
if [ -z "$QUEUE_BACKEND" ]; then
    QUEUE_BACKEND="$(grep -o '"backend": "[^"]*"' "$EXAMPLE" | tail -1 | sed -E 's/^[^:]*: //; s/"//g')"
fi
case "$QUEUE_BACKEND" in
    mutex | lock_free) ;;
    *)
        echo "[ERROR] the queue backend must be mutex or lock_free: $QUEUE_BACKEND" >&2
        exit 2
        ;;
esac

mkdir -p "$WORK"

# the last value of key=... in the lines of one statistics group
# the largest value of key=... over the last line of every channel
worst_channel_value() {
    grep -a "\[STAT\] channel " "$1" | tail -"$MAX_CHANNELS" | grep -ao "\b$2=-\?[0-9]*" | cut -d= -f2 | sort -n | tail -1
}

stat_value() {
    grep -a "\[STAT\] $2 " "$1" | tail -1 | grep -ao "\b$3=-\?[0-9]*" | tail -1 | cut -d= -f2
}

# the example file with four file channels, the first $1 of them of the size
make_config() {
    local channels="$1" target="$WORK/case.json"
    awk -v count="$channels" -v total="$MAX_CHANNELS" -v dir="$VIDEO_DIR" -v size="$SIZE" \
        -v base_dir="$BASE_DIR" -v base_size="$BASE_SIZE" -v video_seconds="$VIDEO_SECONDS" '
        /\{ "type": "file"/ { next }
        { print }
        /"channels": \[/ {
            for (channel = 0; channel < total; channel++) {
                printf "      { \"type\": \"file\", \"path\": \"%s/ch%d_%s_30fps_%ss.mp4\", \"loop\": true }%s\n",
                    (channel < count ? dir : base_dir), channel, (channel < count ? size : base_size),
                    video_seconds, (channel < total - 1 ? "," : "")
            }
        }' "$EXAMPLE" |
        sed -E "s#\"output_dir\": \"[^\"]*\"#\"output_dir\": \"$WORK/out\"#; \
                s#\"decoder_threads\": [0-9]+#\"decoder_threads\": $DECODER_THREADS#; \
                s#\"preset\": \"[^\"]*\"#\"preset\": \"$PRESET\"#; \
                s#\"backend\": \"(mutex|lock_free)\"#\"backend\": \"$QUEUE_BACKEND\"#" |
        if [ -n "$ENCODER_THREADS" ]; then
            # "threads" alone is the encoder's: the decoder's key is decoder_threads
            sed -E "s#^( *)\"threads\": [0-9]+#\\1\"threads\": $ENCODER_THREADS#"
        else
            cat
        fi |
        if [ -n "$TICK_WAIT" ]; then
            sed -E "s#\"tick_wait\": \"[a-z]*\"#\"tick_wait\": \"$TICK_WAIT\"#"
        else
            cat
        fi > "$target"
    echo "$target"
}

# runs the collector and prints "exit cpu_seconds peak_memory_mb elapsed_seconds"
run_measured() {
    local config="$1" log="$2"
    if [ "$SYSTEM" = linux ]; then
        /usr/bin/time -f "%x %U %S %M %e" -o "$WORK/time.txt" \
            "$COLLECTOR" --config "$config" --duration "$SECONDS_PER_RUN" > "$log" 2> "$WORK/run.err"
        awk '{ printf "%d %.2f %d %.1f\n", $1, $2 + $3, $4 / 1024, $5 }' "$WORK/time.txt"
    else
        powershell.exe -NoProfile -Command "
            \$process = Start-Process -FilePath '$COLLECTOR' -ArgumentList '--config','$config','--duration','$SECONDS_PER_RUN' -NoNewWindow -PassThru -RedirectStandardOutput '$log' -RedirectStandardError '$WORK/run.err'
            \$null = \$process.Handle
            \$peak = 0
            while (-not \$process.WaitForExit(200)) {
                \$process.Refresh()
                if (\$process.PeakWorkingSet64 -gt \$peak) { \$peak = \$process.PeakWorkingSet64 }
            }
            '{0} {1:F2} {2:F0} {3:F1}' -f \$process.ExitCode, \$process.TotalProcessorTime.TotalSeconds, (\$peak / 1MB), (\$process.ExitTime - \$process.StartTime).TotalSeconds
        " | tr -d '\r'
    fi
}

if [ ! -s "$CSV" ]; then
    echo "size,channels_of_size,decoder_threads,preset,queue_backend,seconds,elapsed_s,exit,verified,locked,rejected,worst_offset_us,delayed_ticks,unwaited_ticks,tick_missed,frame_dropped,frame_high,packet_dropped,packet_high,stored_packets,write_failures,avg_cores,peak_mem_mb,stored_mb,encoder_threads,collector,tick_wait,worst_lateness_us" > "$CSV"
fi

FIRST_CHANNELS="${STEP_ONLY_CHANNELS:-1}"
LAST_CHANNELS="${STEP_ONLY_CHANNELS:-$MAX_CHANNELS}"
for ((channels = FIRST_CHANNELS; channels <= LAST_CHANNELS; channels++)); do
    config="$(make_config "$channels")"
    log="$WORK/${SIZE}_c${channels}_d${DECODER_THREADS}_${PRESET}_${QUEUE_BACKEND}.txt"
    rm -rf "$WORK/out"
    read -r code cpu_seconds peak_mb elapsed <<< "$(run_measured "$config" "$log")"
    cores="$(awk -v cpu="$cpu_seconds" -v wall="$elapsed" 'BEGIN { printf "%.2f", (wall > 0 ? cpu / wall : 0) }')"
    stored_mb="$(du -sm "$WORK/out" 2>/dev/null | cut -f1)"
    missed="$(grep -ac "tick missed" "$log")"
    echo "$SIZE,$channels,$DECODER_THREADS,$PRESET,$QUEUE_BACKEND,$SECONDS_PER_RUN,$elapsed,$code,$(stat_value "$log" sync verified),$(stat_value "$log" sync locked),$(stat_value "$log" sync rejected),$(stat_value "$log" sync worst_offset_us),$(stat_value "$log" trigger delayed_ticks),$(stat_value "$log" trigger unwaited_ticks),$missed,$(stat_value "$log" queues frame_dropped),$(stat_value "$log" queues frame_high),$(stat_value "$log" queues packet_dropped),$(stat_value "$log" queues packet_high),$(stat_value "$log" output stored_packets),$(stat_value "$log" output write_failures),$cores,$peak_mb,$stored_mb,${ENCODER_THREADS:-$(example_value threads)},$(basename "$COLLECTOR" "$SUFFIX"),${TICK_WAIT:-$(example_value tick_wait)},$(worst_channel_value "$log" worst_lateness_us)" >> "$CSV"
    tail -1 "$CSV"
    rm -rf "$WORK/out"
done
