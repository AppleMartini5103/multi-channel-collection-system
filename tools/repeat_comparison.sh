#!/usr/bin/env bash
# repeats one comparison of two implementations many times and writes one row for each run.
# the same script runs on Windows (Git Bash) and on Linux, so that the two can be put side by side.
#
#   tools/repeat_comparison.sh <stage> [rounds] [seconds]
#
#   http               the two HTTP clients, one send:        collector_tests "[experiment][curl]"
#   encoder            the two encoders, one picture:         collector_tests "[experiment][encoder]"
#   camera             the two camera libraries, camera only: collector_tests "[experiment][ccap]"
#   collector_encoder  the collector for <seconds>, encoder.backend x264 and ffmpeg in turn
#   collector_camera   the collector for <seconds>, a webcam as channel 0, backend opencv and ccap in turn
#
# rounds defaults to 100, seconds to 30. the rows go to docs/experiments/repeat_<stage>_<system>.csv.
#
# the camera stages read camera 0. on a computer with more than one camera:
#   REPEAT_CAMERA_OPENCV=2 REPEAT_CAMERA_CCAP=1 REPEAT_CAMERA_NAME=c920 tools/repeat_comparison.sh camera
# the two libraries number the cameras in their own ways, so each has its own variable. with
# REPEAT_CAMERA_NAME the rows go to repeat_<stage>_<system>_<name>.csv
# run it from the root of the repository, with nothing else working on the machine. the collector
# stages use config/collector.example.json and change only what the stage compares

set -u

STAGE="${1:-}"
ROUNDS="${2:-100}"
SECONDS_PER_RUN="${3:-30}"
# an experiment of the test program waits after each round until the system holds fewer closed
# connections than this (REPEAT_TIME_WAIT_LIMIT). both HTTP clients open one connection for each
# send, 2,000 in a round, and the system keeps the port of a closed connection for a while
# (about 120 s on Windows 11, measured 2026-12-06). without the wait the ports run out near the
# 13th round and every later send fails with "Could not establish connection". the sends failed
# at 28,000 held connections; 4,000 is a margin chosen by the implementation
TIME_WAIT_LIMIT="${REPEAT_TIME_WAIT_LIMIT:-4000}"

case "$(uname -s)" in
    Linux*) SYSTEM=linux; SUFFIX="" ;;
    *) SYSTEM=windows; SUFFIX=".exe" ;;
esac

TESTS="build/collector_tests${SUFFIX}"
COLLECTOR="build/collector${SUFFIX}"
WORK="output/repeat"
export REPEAT_CAMERA_OPENCV="${REPEAT_CAMERA_OPENCV:-0}"
export REPEAT_CAMERA_CCAP="${REPEAT_CAMERA_CCAP:-0}"
CAMERA_NAME="${REPEAT_CAMERA_NAME:-}"
CSV="docs/experiments/repeat_${STAGE}_${SYSTEM}${CAMERA_NAME:+_$CAMERA_NAME}.csv"

mkdir -p "$WORK"

# the connections the system still holds after their close; a new connection cannot use their ports
time_wait_count() {
    if [ "$SYSTEM" = linux ]; then
        ss -tan state time-wait 2>/dev/null | tail -n +2 | wc -l
    else
        netstat -an 2>/dev/null | grep -c TIME_WAIT
    fi
}

# the last value of key=... in the lines of one statistics group
stat_value() {
    grep -a "\[STAT\] $2 " "$1" | tail -1 | grep -ao "\b$3=-\?[0-9]*" | tail -1 | cut -d= -f2
}

# one experiment of the test program: every "[experiment] key=value ..." line becomes a row
run_experiment() {
    local tag="$1"
    local round line header
    local failed=0
    for round in $(seq 1 "$ROUNDS"); do
        "$TESTS" "[experiment][$tag]" > "$WORK/experiment.out" 2>&1
        grep -a "^\[experiment\] " "$WORK/experiment.out" | tr -d '\r' > "$WORK/experiment.txt"
        if grep -aq "FAILED" "$WORK/experiment.out" || [ ! -s "$WORK/experiment.txt" ]; then
            # a round that failed, also after some results: keep what the test program said
            grep -av "^\[[A-Z]\]\[" "$WORK/experiment.out" | tail -40 > "$WORK/failed_${STAGE}_round_${round}.txt"
            failed=$((failed + 1))
        fi
        if [ ! -s "$CSV" ]; then
            header=$(head -1 "$WORK/experiment.txt" | sed -E 's/^\[experiment\] //; s/=[^ ]*//g; s/ /,/g')
            echo "round,$header" > "$CSV"
        fi
        while IFS= read -r line; do
            echo "$round,$(echo "$line" | sed -E 's/^\[experiment\] //; s/[a-z_0-9]+=//g; s/ /,/g')" >> "$CSV"
        done < "$WORK/experiment.txt"
        echo "round $round of $ROUNDS: $(wc -l < "$WORK/experiment.txt") lines, time_wait=$(time_wait_count)"
        while [ "$(time_wait_count)" -gt "$TIME_WAIT_LIMIT" ]; do
            sleep 1
        done
    done
    echo "failed rounds: $failed (their output is in $WORK/failed_${STAGE}_round_*.txt)"
}

# the collector for SECONDS_PER_RUN with the given settings file; one row
run_collector() {
    local round="$1" variant="$2" config="$3"
    local log="$WORK/run.txt"
    rm -rf "$WORK/out"
    "$COLLECTOR" --config "$config" --duration "$SECONDS_PER_RUN" > "$log" 2> "$WORK/run.err"
    local code=$?
    if [ ! -s "$CSV" ]; then
        echo "round,variant,seconds,exit,verified,locked,rejected,worst_offset_us,delayed_ticks,unwaited_ticks,frame_dropped,packet_dropped,packet_high,stored_packets,write_failures" > "$CSV"
    fi
    echo "$round,$variant,$SECONDS_PER_RUN,$code,$(stat_value "$log" sync verified),$(stat_value "$log" sync locked),$(stat_value "$log" sync rejected),$(stat_value "$log" sync worst_offset_us),$(stat_value "$log" trigger delayed_ticks),$(stat_value "$log" trigger unwaited_ticks),$(stat_value "$log" queues frame_dropped),$(stat_value "$log" queues packet_dropped),$(stat_value "$log" queues packet_high),$(stat_value "$log" output stored_packets),$(stat_value "$log" output write_failures)" >> "$CSV"
    tail -1 "$CSV"
    rm -rf "$WORK/out"
}

make_config() {
    # $1 encoder backend, $2 webcam backend or "" for the four files
    local target="$WORK/case_$1_${2:-files}.json"
    sed -E "s#\"output_dir\": \"[^\"]*\"#\"output_dir\": \"$WORK/out\"#; s#\"backend\": \"x264\"#\"backend\": \"$1\"#" \
        config/collector.example.json > "$target"
    if [ -n "$2" ]; then
        local camera="$REPEAT_CAMERA_OPENCV"
        [ "$2" = ccap ] && camera="$REPEAT_CAMERA_CCAP"
        sed -i -E "0,/\\{ \"type\": \"file\"[^}]*\\}/s##{ \"type\": \"webcam\", \"path\": \"$camera\", \"backend\": \"$2\" }#" "$target"
    fi
    echo "$target"
}

case "$STAGE" in
    http) run_experiment curl ;;
    encoder) run_experiment encoder ;;
    camera) run_experiment ccap ;;
    collector_encoder)
        for round in $(seq 1 "$ROUNDS"); do
            run_collector "$round" x264 "$(make_config x264 "")"
            run_collector "$round" ffmpeg "$(make_config ffmpeg "")"
        done
        ;;
    collector_camera)
        for round in $(seq 1 "$ROUNDS"); do
            run_collector "$round" opencv "$(make_config x264 opencv)"
            run_collector "$round" ccap "$(make_config x264 ccap)"
        done
        ;;
    *)
        echo "usage: tools/repeat_comparison.sh <http|encoder|camera|collector_encoder|collector_camera> [rounds] [seconds]" >&2
        exit 2
        ;;
esac
