#!/usr/bin/env bash
# Runs the chaos test many times with different seeds, two at a time.
#
# Usage: tests/chaos/repeat.sh RUNS RESULTS.csv [first seed, default 1000]
set -uo pipefail
cd "$(dirname "$0")/../.."
runs=$1
export RESULTS=$2
first=${3:-1000}
rm -f "$RESULTS"
SEED=$first tests/chaos/run.sh "${BUILD:-build/debug}" >/dev/null 2>&1  # alone, so that it writes the CSV header
seq $((first + 1)) $((first + runs - 1)) |
    xargs -P 2 -I{} bash -c 'SEED={} tests/chaos/run.sh "${BUILD:-build/debug}" >"/tmp/taskforge-chaos-{}.log" 2>&1 && rm "/tmp/taskforge-chaos-{}.log" || echo "seed {} did not pass; see /tmp/taskforge-chaos-{}.log"'
awk -F, 'NR > 1 { runs++; if ($2 != "PASSED") bad++; jobs += $3; lost += $4; again += $9; recovered += $10;
                  extra += $7 - $6; faults += $11 + $12 + $13 + $14 + $15 }
         END { printf "%d runs, %d not passed, %d faults, %d jobs acknowledged, %d lost, %d jobs ran again, %d leases recovered, %d repeated unprotected effects\n",
                      runs, bad, faults, jobs, lost, again, recovered, extra }' "$RESULTS"
