#!/usr/bin/env bash
# Chaos test: clients post jobs while faults are injected at random. Afterwards,
# every job the API acknowledged must be done, with one protected effect.
#
# Usage: tests/chaos/run.sh [build directory]      (default: build/debug)
# Settings: ROUNDS (default 8 faults), SEED (random)
#           RESULTS (a CSV file to add one line to)
#
# Faults:
#   kill-worker    SIGKILL a worker process and start another
#   freeze-worker  SIGSTOP a worker for longer than a lease, then let it go on:
#                  a zombie that still believes it owns its jobs
#   kill-database  SIGKILL PostgreSQL and start it again
#   freeze-database  stop PostgreSQL from answering, without closing anything
#   cut-connections  end every database session
#
# It starts its own PostgreSQL container and removes it at the end.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
build=${1:-$root/build/debug}
rounds=${ROUNDS:-8}
seed=${SEED:-$RANDOM}
name=taskforge-chaos-$$
db_port=$((20000 + RANDOM % 10000))
api_port=$((30000 + RANDOM % 10000))
work=$(mktemp -d)
workers=()
clients=()
api=

cleanup() {
    set +e
    for pid in ${clients[@]+"${clients[@]}"}; do kill "$pid" 2>/dev/null; done
    for pid in ${workers[@]+"${workers[@]}"} $api; do kill -9 "$pid" 2>/dev/null; done
    wait 2>/dev/null
    docker rm -f "$name" >/dev/null 2>&1
    if [ "${passed:-no}" = yes ]; then rm -rf "$work"; else echo "Logs are in $work" >&2; fi
}
trap cleanup EXIT
started_at=$SECONDS
RANDOM=$seed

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
# makes that safe when an answer is lost. One in five also posts a duplicate.
post_job() {
    local body="{\"type\":\"test\",\"max_attempts\":50,\"idempotency_key\":\"job-$1\",\"payload\":{\"sleep_ms\":$((RANDOM % 120))}}"
    for _ in $(seq 300); do
        if answer=$(curl -sf -m 10 "http://127.0.0.1:$api_port/v1/jobs" \
                    -H 'Content-Type: application/json' -d "$body"); then
            echo "$answer" | sed -E 's/.*"id":([0-9]+).*/\1/'
            [ $(($1 % 5)) = 0 ] && curl -s -o /dev/null -m 10 "http://127.0.0.1:$api_port/v1/jobs" \
                -H 'Content-Type: application/json' -d "$body"
            return 0
        fi
        sleep 0.2
    done
    echo "job $1 was never accepted" >&2
}

# Client $1 of 8 posts jobs $1, $1 + 8 and so on until the faults are over.
run_client() {
    local n=$1
    while [ ! -e "$work/stop" ]; do
        echo "$n" >>"$work/posted.$1"
        post_job "$n" >>"$work/acknowledged.$1"
        n=$((n + 8))
    done
}

echo "Starting PostgreSQL on port $db_port"
docker run -d --name "$name" -e POSTGRES_PASSWORD=chaos -p "127.0.0.1:$db_port:5432" postgres:16 >/dev/null
wait_for_database
"$build/taskforge" migrate >/dev/null
sql <"$root/tests/chaos/schema.sql"

"$build/taskforge" api 2>"$work/api.log" &
api=$!
for slot in 0 1 2; do start_worker $slot; done

echo "Seed $seed: posting jobs while injecting $rounds faults"
clients=()
for n in 1 2 3 4 5 6 7 8; do
    run_client $n 2>>"$work/clients.log" &
    clients+=($!)
done

faults=(kill-worker kill-worker freeze-worker kill-database freeze-database cut-connections)
injected=
for _ in $(seq "$rounds"); do
    sleep "0.$((RANDOM % 9 + 1))"
    fault=${faults[$((RANDOM % ${#faults[@]}))]}
    slot=$((RANDOM % 3))
    injected="$injected $fault"
    case $fault in
        kill-worker)
            kill -9 "${workers[$slot]}" 2>/dev/null || true
            wait "${workers[$slot]}" 2>/dev/null || true
            start_worker $slot
            ;;
        freeze-worker)
            kill -STOP "${workers[$slot]}" 2>/dev/null || true
            sleep 4  # the lease is 3 seconds
            kill -CONT "${workers[$slot]}" 2>/dev/null || true
            ;;
        kill-database)
            docker kill "$name" >/dev/null  # PostgreSQL must recover from its log
            sleep "0.$((RANDOM % 9 + 1))"
            docker start "$name" >/dev/null
            wait_for_database
            ;;
        freeze-database)
            docker pause "$name" >/dev/null
            sleep $((RANDOM % 5 + 1))
            docker unpause "$name" >/dev/null
            ;;
        cut-connections)
            sql -c "SELECT count(pg_terminate_backend(pid)) FROM pg_stat_activity
                    WHERE backend_type = 'client backend' AND pid <> pg_backend_pid()" >/dev/null
            ;;
    esac
done
touch "$work/stop"
wait "${clients[@]}"
clients=()
jobs=$(cat "$work"/posted.* | wc -l | tr -d ' ')
cat "$work"/acknowledged.* >"$work/acknowledged"
count() { echo "$injected" | tr ' ' '\n' | grep -c "^$1\$" || true; }
echo "Injected:$injected"

# A worker started while the database was down exits, so make sure some run.
for slot in 0 1 2; do kill -0 "${workers[$slot]}" 2>/dev/null || start_worker $slot; done
for _ in $(seq 600); do
    for slot in 0 1 2; do kill -0 "${workers[$slot]}" 2>/dev/null || start_worker $slot; done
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
SELECT 'jobs_run_again', count(DISTINCT job_id) FROM runs WHERE attempt > 1;
SELECT 'leases_recovered', count(*) FROM jobs WHERE last_error LIKE 'lease expired%';
SQL
} | sql >"$work/result"
cat "$work/result"

value() { sed -n "s/^$1|//p" "$work/result"; }
[ "$(value acknowledged)" = "$jobs" ] && [ "$(value lost)" = 0 ] && [ "$(value jobs)" = "$jobs" ] &&
    [ "$(value not_done)" = 0 ] && [ "$(value effects_protected)" = "$jobs" ] && passed=yes
outcome=FAILED
[ "${passed:-no}" = yes ] && outcome=PASSED
if [ -n "${RESULTS:-}" ]; then
    [ -s "$RESULTS" ] || echo "seed,outcome,acknowledged,lost,not_done,protected_effects,unprotected_effects,runs,jobs_run_again,leases_recovered,kill_worker,freeze_worker,kill_database,freeze_database,cut_connections,seconds" >"$RESULTS"
    echo "$seed,$outcome,$(value acknowledged),$(value lost),$(value not_done),$(value effects_protected),$(value effects_unprotected),$(value runs),$(value jobs_run_again),$(value leases_recovered),$(count kill-worker),$(count freeze-worker),$(count kill-database),$(count freeze-database),$(count cut-connections),$((SECONDS - started_at))" >>"$RESULTS"
fi
if [ "${passed:-no}" = yes ]; then
    echo "PASSED: no job lost, and one protected effect per job"
else
    echo "FAILED" >&2
    exit 1
fi
