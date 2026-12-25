#!/usr/bin/env bash
# Shows how the jobs table grows and what that does to claiming: with normal
# cleaning, without any, and with a forgotten transaction that prevents it.
#
# Usage: bench/churn.sh [jobs, default 300000]     writes bench/results/churn.csv
set -euo pipefail
cd "$(dirname "$0")/.."
eval "$(bench/database.sh start)"
trap 'bench/database.sh stop' EXIT
build/release/taskforge migrate >/dev/null
# Checks for work every 5 seconds instead of 60, so that a short run shows what
# a long one would.
docker exec taskforge-bench psql -q -U postgres -d bench -c "ALTER SYSTEM SET autovacuum_naptime = 5" -c "SELECT pg_reload_conf()" >/dev/null
echo "experiment,settings,metric,value" >bench/results/churn.csv
jobs=${1:-300000}
# The forgotten transaction makes every claim slower than the last, so that
# case gets fewer jobs, and is compared with the same number without it.
for variant in "jobs=$jobs" "jobs=$jobs autovacuum=0" "jobs=$((jobs / 5))" "jobs=$((jobs / 5)) old_tx=1"; do
    bench/quiet.sh
    # shellcheck disable=SC2086
    build/release/taskforge_bench churn $variant >>bench/results/churn.csv
done
