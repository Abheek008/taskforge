#!/usr/bin/env bash
# Compares builds fairly: they take turns, so that whatever else the computer
# is doing affects all of them alike.
#
# Usage: bench/compare.sh NAME REPETITIONS label=path/to/taskforge_bench ... -- "experiment settings" ...
# Writes bench/results/NAME.csv, with the label added to the settings.
set -euo pipefail
cd "$(dirname "$0")/.."
results=bench/results/$1.csv
repetitions=$2
shift 2
builds=()
while [ "$1" != -- ]; do builds+=("$1"); shift; done
shift
eval "$(bench/database.sh start)"
trap 'bench/database.sh stop' EXIT
build/release/taskforge migrate >/dev/null
echo "repetition,experiment,settings,metric,value" >"$results"
for repetition in $(seq "$repetitions"); do
    for experiment in "$@"; do
        bench/quiet.sh
        for build in "${builds[@]}"; do
            # shellcheck disable=SC2086  # the settings are separate arguments
            "${build#*=}" $experiment | sed -E "s/^([^,]*),/$repetition,\1,build=${build%%=*} /" >>"$results"
        done
    done
done
