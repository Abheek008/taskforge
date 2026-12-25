#!/usr/bin/env bash
# Starts (or removes) a PostgreSQL container that is used only for benchmarks.
# It has PostgreSQL's default settings, plus pg_stat_statements to see which
# queries cost most.
#
# Usage: bench/database.sh start|stop
#   eval "$(bench/database.sh start)"   also sets TASKFORGE_DATABASE_URL
set -euo pipefail
name=taskforge-bench
port=${BENCH_PORT:-55432}
case ${1:-} in
    start)
        docker rm -f $name >/dev/null 2>&1 || true
        docker run -d --name $name -e POSTGRES_PASSWORD=bench -e POSTGRES_DB=bench \
            -p "127.0.0.1:$port:5432" postgres:16 \
            -c shared_preload_libraries=pg_stat_statements -c pg_stat_statements.track_planning=on \
            -c track_io_timing=on >/dev/null
        for _ in $(seq 100); do
            docker exec $name pg_isready -q -h 127.0.0.1 -U postgres 2>/dev/null && break
            sleep 0.2
        done
        docker exec $name psql -q -U postgres -d bench -c "CREATE EXTENSION pg_stat_statements" >/dev/null
        echo "export TASKFORGE_DATABASE_URL='host=127.0.0.1 port=$port user=postgres password=bench dbname=bench'"
        ;;
    stop) docker rm -f -v $name >/dev/null ;;
    *) echo "Usage: bench/database.sh start|stop" >&2; exit 2 ;;
esac
