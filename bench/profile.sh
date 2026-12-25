#!/usr/bin/env bash
# Shows where the time goes: the cost of each query, what sessions wait for,
# and the price of one network round trip.
#
# Usage: bench/profile.sh >bench/results/NAME.profile.txt
set -euo pipefail
cd "$(dirname "$0")/.."
eval "$(bench/database.sh start)"
trap 'bench/database.sh stop' EXIT
build/release/taskforge migrate >/dev/null
sql() { docker exec -i taskforge-bench psql -U postgres -d bench "$@"; }

profile() {  # $1: title, rest: experiment
    local title=$1
    shift
    sql -qAtc "SELECT pg_stat_statements_reset()" >/dev/null
    build/release/taskforge_bench "$@" >/tmp/taskforge-profile.csv &
    local bench=$!
    sleep 2
    # What each busy session is doing, looked at 100 times.
    for _ in $(seq 100); do
        echo "SELECT coalesce(wait_event_type || ': ' || wait_event, 'running') FROM pg_stat_activity
              WHERE datname = 'bench' AND backend_type = 'client backend' AND pid <> pg_backend_pid()
                AND application_name <> 'psql' AND wait_event IS DISTINCT FROM 'ClientRead';
              SELECT pg_sleep(0.02) \\g /dev/null"
    done | sql -qAt >/tmp/taskforge-waits.txt
    wait $bench
    echo "=== $title"
    grep -E 'jobs_per_s|cores' /tmp/taskforge-profile.csv | sed -E 's/.*,([a-z_]+),([0-9.]+)$/\1 \2/'
    echo "--- busy sessions, by what they were waiting for (100 looks)"
    sort /tmp/taskforge-waits.txt | grep . | uniq -c | sort -rn | head -8
    echo "--- queries, mean time in milliseconds"
    sql -c "SELECT left(regexp_replace(query, '\\s+', ' ', 'g'), 60) AS query, calls,
                   round(mean_plan_time::numeric, 3) AS plan, round(mean_exec_time::numeric, 3) AS run,
                   round((100 * (total_plan_time + total_exec_time) /
                          sum(total_plan_time + total_exec_time) OVER ())::numeric, 1) AS percent
            FROM pg_stat_statements WHERE calls > 200 ORDER BY total_plan_time + total_exec_time DESC LIMIT 8"
}

echo "=== round trip: 5000 empty queries on one connection, from this computer"
build/release/taskforge_bench round_trip
profile "throughput, 1 worker" throughput workers=1 seconds=4
profile "throughput, 16 workers" throughput workers=16 seconds=4
profile "enqueue, 16 clients, with NOTIFY" enqueue clients=16
profile "enqueue, 16 clients, without NOTIFY" enqueue clients=16 notify=0
