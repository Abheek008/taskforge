#!/usr/bin/env bash
# Prints the plan PostgreSQL really used for each of TaskForge's queries, on a
# table of a million jobs.
#
# Usage: bench/plans.sh >bench/results/plans.txt
set -euo pipefail
cd "$(dirname "$0")/.."
eval "$(bench/database.sh start)"
trap 'bench/database.sh stop' EXIT
build/release/taskforge migrate >/dev/null
build/release/taskforge_bench plans
docker logs taskforge-bench 2>&1 | awk '
    /LOG:  PLAN OF: end/ { exit }
    /LOG:  PLAN OF: / { sub(/.*PLAN OF: /, ""); print "\n=== " $0; on = 1; skip = 1; next }
    /LOG:  duration: / { skip = 0; sub(/.*duration: /, ""); sub(/  plan:.*/, ""); print "time: " $0; body = 0; next }
    /^[0-9-]+ [0-9:.]+ UTC/ { skip = 1; next }
    on && !skip && /cost=/ { body = 1 }
    on && !skip && body { print }'
