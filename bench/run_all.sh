#!/usr/bin/env bash
# Runs the benchmarks and saves every measurement.
#
# Usage: bench/run_all.sh NAME [repetitions, default 5]
# Needs a release build (cmake --preset release && cmake --build --preset release).
#
# Writes bench/results/NAME.csv (repetition,experiment,settings,metric,value) and
# bench/results/NAME.environment.txt. ONLY=pattern runs matching settings only.
set -euo pipefail
cd "$(dirname "$0")/.."
name=$1
repetitions=${2:-5}
bench=build/release/taskforge_bench
results=bench/results/$name.csv
experiments=(
    "throughput workers=1" "throughput workers=2" "throughput workers=4"
    "throughput workers=8" "throughput workers=16"
    "throughput workers=1 handler_ms=50" "throughput workers=4 handler_ms=50"
    "throughput workers=16 handler_ms=50"
    "throughput workers=8 sync=0"
    "drain jobs=10000 workers=8"
    "claim_batch batch=1" "claim_batch batch=10" "claim_batch batch=50"
    "enqueue clients=1" "enqueue clients=4" "enqueue clients=16"
    "enqueue clients=16 notify=0" "enqueue clients=16 sync=0"
    "enqueue clients=4 per_tx=100" "enqueue clients=4 payload=10000"
    "latency rate=50 notify=0" "latency rate=50 notify=1"
    "latency rate=500 notify=0" "latency rate=500 notify=1"
    "latency rate=200 notify=1 workers=8 handler_ms=20 payload=1000"
    "latency rate=400 workers=8 handler_ms=10 seconds=20 depth=1"
    "latency rate=800 workers=8 handler_ms=10 seconds=20 depth=1"
    "pgbench clients=8"
)

eval "$(bench/database.sh start)"
trap 'bench/database.sh stop' EXIT
build/release/taskforge migrate >/dev/null
docker exec taskforge-bench pgbench -q -i -s 10 -U postgres bench >/dev/null 2>&1

{
    echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "commit: $(git rev-parse --short HEAD)$([ -z "$(git status --porcelain -- src include bench/*.cpp)" ] || echo " plus uncommitted changes")"
    if [ "$(uname)" = Darwin ]; then
        echo "computer: $(sysctl -n hw.model), $(sysctl -n machdep.cpu.brand_string)," \
             "$(sysctl -n hw.perflevel0.physicalcpu) fast + $(sysctl -n hw.perflevel1.physicalcpu) efficient cores," \
             "$(($(sysctl -n hw.memsize) / 1073741824)) GB memory"
        echo "system: macOS $(sw_vers -productVersion)"
        echo "power: $(pmset -g batt | head -1 | sed "s/.*'\(.*\)'.*/\1/")"
    else
        echo "computer: $(lscpu | sed -n 's/^Model name: *//p'), $(nproc) processors, $(free -g | awk '/Mem/ {print $2}') GB memory"
        echo "system: $(uname -sr)"
    fi
    echo "docker: $(docker info --format '{{.ServerVersion}}, {{.NCPU}} CPUs, {{.MemTotal}} bytes of memory, kernel {{.KernelVersion}}')"
    echo "postgresql: $(docker exec taskforge-bench psql -U postgres -d bench -Atc 'SHOW server_version'), default settings plus pg_stat_statements"
    echo "compiler: $(c++ --version | head -1)"
    echo "build: $(grep -E '^CMAKE_BUILD_TYPE:' build/release/CMakeCache.txt | cut -d= -f2), $(grep -E '^CMAKE_CXX_FLAGS_RELWITHDEBINFO:' build/release/CMakeCache.txt | cut -d= -f2-)"
    echo "libpqxx: $(cat "$(sed -n 's/^libpqxx_DIR:PATH=//p' build/release/CMakeCache.txt)"/libpqxx-config-version.cmake 2>/dev/null | sed -n 's/^set(PACKAGE_VERSION "\(.*\)")/\1/p' | head -1)"
    echo "repetitions: $repetitions"
} >"bench/results/$name.environment.txt"

echo "repetition,experiment,settings,metric,value" >"$results"
for repetition in $(seq "$repetitions"); do
    bench/quiet.sh
    for experiment in "${experiments[@]}"; do
        [[ $experiment == *${ONLY:-}* ]] || continue
        case $experiment in
            pgbench*)
                for script in tpcb-like simple-update; do
                    tps=$(docker exec taskforge-bench pgbench -n -c 8 -j 4 -T 5 -b $script -U postgres bench 2>/dev/null | sed -n 's/^tps = \([0-9.]*\).*/\1/p')
                    echo "$repetition,pgbench,clients=8 script=$script,tps,$tps" >>"$results"
                done
                ;;
            *)
                # shellcheck disable=SC2086  # the settings are separate arguments
                $bench $experiment | sed "s/^/$repetition,/" >>"$results"
                ;;
        esac
    done
    echo "repetition $repetition of $repetitions done"
done
