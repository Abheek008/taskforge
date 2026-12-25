#!/usr/bin/env bash
# Loads the REST API with Vegeta at constant rates and saves every measurement.
#
# Usage: bench/http.sh [repetitions, default 5]     writes bench/results/http.csv
# Needs vegeta (brew install vegeta) and a release build.
set -euo pipefail
cd "$(dirname "$0")/.."
eval "$(bench/database.sh start)"
work=$(mktemp -d)
api=
trap 'kill $api 2>/dev/null || true; wait 2>/dev/null || true; bench/database.sh stop; rm -rf "$work"' EXIT
build/release/taskforge migrate >/dev/null
export TASKFORGE_HTTP_PORT=18090 TASKFORGE_LOG_LEVEL=error
url=http://127.0.0.1:$TASKFORGE_HTTP_PORT

body() { printf '{"type":"bench","payload":{"data":"%s"}}' "$(head -c "$1" /dev/zero | tr '\0' x)"; }
body 100 >"$work/100"
body 10000 >"$work/10000"

results=bench/results/http.csv
echo "repetition,experiment,settings,metric,value" >"$results"
for repetition in $(seq "${1:-5}"); do
    bench/quiet.sh
    for run in "100 100 8" "500 100 8" "1000 100 8" "2000 100 8" "500 10000 8" "1000 100 1"; do
        read -r rate payload pool <<<"$run"
        docker exec taskforge-bench psql -q -U postgres -d bench -c "TRUNCATE jobs" -c CHECKPOINT
        TASKFORGE_API_POOL_SIZE=$pool build/release/taskforge api 2>/dev/null &
        api=$!
        for _ in $(seq 50); do curl -sf "$url/readyz" >/dev/null && break; sleep 0.1; done
        attack() {
            echo "POST $url/v1/jobs" | vegeta attack -rate "$rate" -duration "$1" -timeout 10s \
                -header 'Content-Type: application/json' -body "$work/$payload"
        }
        attack 2s >/dev/null  # warm up
        attack 8s | vegeta report -type json | python3 -c '
import json, sys
r = json.load(sys.stdin)
prefix = sys.argv[1]
ms = lambda ns: round(ns / 1e6, 3)
for name, value in (("p50_ms", ms(r["latencies"]["50th"])), ("p95_ms", ms(r["latencies"]["95th"])),
                    ("p99_ms", ms(r["latencies"]["99th"])), ("max_ms", ms(r["latencies"]["max"])),
                    ("accepted_per_s", round(r["throughput"], 1)), ("success_percent", 100 * r["success"])):
    print(prefix + name + "," + str(value))
' "$repetition,http_enqueue,rate=$rate payload=$payload pool=$pool," >>"$results"
        kill $api
        wait $api 2>/dev/null || true
    done
done
