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
# run it from the root of the repository, with nothing else working on the machine. the collector
# stages use config/collector.example.json and change only what the stage compares

set -u

STAGE="${1:-}"
ROUNDS="${2:-100}"
SECONDS_PER_RUN="${3:-30}"

case "$(uname -s)" in
    Linux*) SYSTEM=linux; SUFFIX="" ;;
    *) SYSTEM=windows; SUFFIX=".exe" ;;
esac

TESTS="build/collector_tests${SUFFIX}"
COLLECTOR="build/collector${SUFFIX}"
WORK="output/repeat"
CSV="docs/experiments/repeat_${STAGE}_${SYSTEM}.csv"

mkdir -p "$WORK"

# the last value of key=... in the lines of one statistics group
stat_value() {
    grep -a "\[STAT\] $2 " "$1" | tail -1 | grep -ao "\b$3=-\?[0-9]*" | tail -1 | cut -d= -f2
}

# one experiment of the test program: every "[experiment] key=value ..." line becomes a row
run_experiment() {
    local tag="$1"
    local round line header
    for round in $(seq 1 "$ROUNDS"); do
        "$TESTS" "[experiment][$tag]" 2>/dev/null | grep -a "^\[experiment\] " | tr -d '\r' > "$WORK/experiment.txt"
        if [ ! -s "$CSV" ]; then
            header=$(head -1 "$WORK/experiment.txt" | sed -E 's/^\[experiment\] //; s/=[^ ]*//g; s/ /,/g')
            echo "round,$header" > "$CSV"
        fi
        while IFS= read -r line; do
            echo "$round,$(echo "$line" | sed -E 's/^\[experiment\] //; s/[a-z_0-9]+=//g; s/ /,/g')" >> "$CSV"
        done < "$WORK/experiment.txt"
        echo "round $round of $ROUNDS: $(wc -l < "$WORK/experiment.txt") lines"
    done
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
        sed -i -E "0,/\\{ \"type\": \"file\"[^}]*\\}/s##{ \"type\": \"webcam\", \"path\": \"0\", \"backend\": \"$2\" }#" "$target"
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
