#!/usr/bin/env bash
# Chaos test: clients post jobs while worker processes and PostgreSQL itself are
# killed with SIGKILL. Afterwards, every job the API acknowledged must be done.
#
# Usage: tests/chaos/run.sh [build directory]      (default: build/debug)
# Settings: JOBS (default 1000), ROUNDS (6), RESTARTS (2, at most ROUNDS)
#
# It starts its own PostgreSQL container and removes it at the end.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
build=${1:-$root/build/debug}
jobs=${JOBS:-1000}
rounds=${ROUNDS:-6}
restarts=${RESTARTS:-2}
name=taskforge-chaos-$$
db_port=$((20000 + RANDOM % 10000))
api_port=$((30000 + RANDOM % 10000))
work=$(mktemp -d)
workers=()
api=

cleanup() {
    set +e
    for pid in ${workers[@]+"${workers[@]}"} $api; do kill -9 "$pid" 2>/dev/null; done
    wait 2>/dev/null
    docker rm -f "$name" >/dev/null 2>&1
    if [ "${passed:-no}" = yes ]; then rm -rf "$work"; else echo "Logs are in $work" >&2; fi
}
trap cleanup EXIT

sql() { docker exec -i "$name" psql -v ON_ERROR_STOP=1 -U postgres -d postgres -Atq "$@"; }

wait_for_database() {
    for _ in $(seq 150); do
        # -h: during first start the image runs a temporary server without TCP.
        docker exec "$name" pg_isready -q -h 127.0.0.1 -U postgres 2>/dev/null && return
        sleep 0.2
    done
    echo "PostgreSQL did not become ready" >&2
    return 1
}

export TASKFORGE_DATABASE_URL="host=127.0.0.1 port=$db_port user=postgres password=chaos dbname=postgres connect_timeout=2"
export TASKFORGE_WORKERS=4 TASKFORGE_POLL_MS=50 TASKFORGE_METRICS_PORT=0 TASKFORGE_LOG_LEVEL=warning
export TASKFORGE_LEASE_MS=3000 TASKFORGE_HEARTBEAT_MS=500 TASKFORGE_REAP_MS=500
export TASKFORGE_BACKOFF_BASE_MS=10 TASKFORGE_BACKOFF_CAP_MS=200
export TASKFORGE_HTTP_PORT=$api_port

start_worker() {  # $1: slot
    "$build/taskforge_test_worker" 2>>"$work/worker$1.log" &
    workers[$1]=$!
}

# Posts one job until the API confirms it, as a careful client would. The key
# makes that safe when an answer is lost.
post_job() {
    local body="{\"type\":\"test\",\"max_attempts\":50,\"idempotency_key\":\"job-$1\",\"payload\":{\"sleep_ms\":$((RANDOM % 40))}}"
    for _ in $(seq 300); do
        if answer=$(curl -sf -m 10 "http://127.0.0.1:$api_port/v1/jobs" \
                    -H 'Content-Type: application/json' -d "$body"); then
            echo "$answer" | sed -E 's/.*"id":([0-9]+).*/\1/'
            return
        fi
        sleep 0.2
    done
    echo "job $1 was never accepted" >&2
}
export -f post_job
export api_port

echo "Starting PostgreSQL on port $db_port"
docker run -d --name "$name" -e POSTGRES_PASSWORD=chaos -p "127.0.0.1:$db_port:5432" postgres:16 >/dev/null
wait_for_database
"$build/taskforge" migrate >/dev/null
sql <"$root/tests/chaos/schema.sql"

"$build/taskforge" api 2>"$work/api.log" &
api=$!
for slot in 0 1 2; do start_worker $slot; done

echo "Posting $jobs jobs while killing workers and the database"
seq "$jobs" | xargs -P 8 -I{} bash -c 'post_job {}' >"$work/acknowledged" 2>"$work/clients.log" &
clients=$!

kills=0
for round in $(seq "$rounds"); do
    sleep 0.$((RANDOM % 9 + 1))
    slot=$((RANDOM % 3))
    kill -9 "${workers[$slot]}" 2>/dev/null || true
    wait "${workers[$slot]}" 2>/dev/null || true
    kills=$((kills + 1))
    if [ "$round" -le "$restarts" ]; then
        docker kill "$name" >/dev/null  # SIGKILL: PostgreSQL must recover from its log
        sleep 1
        docker start "$name" >/dev/null
        wait_for_database
    fi
    start_worker $slot || true
done
wait "$clients"
echo "Killed $kills workers and restarted the database $restarts times; waiting for the queue to empty"

# A worker started while the database was down exits, so make sure some run.
for slot in 0 1 2; do kill -0 "${workers[$slot]}" 2>/dev/null || start_worker $slot; done
for _ in $(seq 300); do
    left=$(sql -c "SELECT count(*) FROM jobs WHERE status IN ('pending', 'running')")
    [ "$left" = 0 ] && break
    sleep 0.2
done

{ echo "CREATE TEMP TABLE acknowledged (id BIGINT); COPY acknowledged FROM STDIN;"
  cat "$work/acknowledged"
  echo "\\."
  cat <<'SQL'
SELECT 'acknowledged', count(*) FROM acknowledged;
SELECT 'lost', count(*) FROM acknowledged a WHERE NOT EXISTS (SELECT 1 FROM jobs j WHERE j.id = a.id AND j.status = 'done');
SELECT 'jobs', count(*) FROM jobs;
SELECT 'not_done', count(*) FROM jobs WHERE status <> 'done';
SELECT 'effects_protected', count(*) FROM protected_effects;
SELECT 'effects_unprotected', count(*) FROM unprotected_effects;
SELECT 'runs', count(*) FROM runs;
SQL
} | sql >"$work/result"
cat "$work/result"

value() { sed -n "s/^$1|//p" "$work/result"; }
[ "$(value acknowledged)" = "$jobs" ] && [ "$(value lost)" = 0 ] && [ "$(value jobs)" = "$jobs" ] &&
    [ "$(value not_done)" = 0 ] && [ "$(value effects_protected)" = "$jobs" ] && passed=yes
if [ "${passed:-no}" = yes ]; then
    echo "PASSED: no job lost, and one protected effect per job"
else
    echo "FAILED" >&2
    exit 1
fi
