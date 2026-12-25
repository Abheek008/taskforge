#!/usr/bin/env bash
# From a fresh clone to a working demo: starts PostgreSQL in Docker, builds
# TaskForge, creates the schema and runs the orders example. Safe to repeat.
#
# Needs Docker, CMake, Ninja, a C++20 compiler and libpq; see README.md.
set -euo pipefail
cd "$(dirname "$0")/.."

for tool in docker cmake ninja; do
    command -v $tool >/dev/null || { echo "Please install $tool first; see README.md" >&2; exit 1; }
done
docker info >/dev/null 2>&1 || { echo "Please start Docker first" >&2; exit 1; }

if [ ! -f .env ]; then
    # A random password, in a file that Git ignores.
    sed "s/change_this_local_password/$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')/" .env.example >.env
    echo "Created .env with a random password"
fi

echo "Starting PostgreSQL"
docker compose --env-file .env -f deploy/docker-compose.yml up -d --wait 2>&1 | tail -1

echo "Building; the first time takes a few minutes"
cmake --preset debug >/dev/null
cmake --build --preset debug | tail -1

set -a
# shellcheck disable=SC1091
source .env
set +a
: "${TASKFORGE_DATABASE_URL:=host=127.0.0.1 port=$POSTGRES_PORT dbname=$POSTGRES_DB user=$POSTGRES_USER password=$POSTGRES_PASSWORD}"
export TASKFORGE_DATABASE_URL

./build/debug/taskforge migrate
echo
./build/debug/taskforge_orders_example
