#!/usr/bin/env bash
# Prepares everything, then runs the API with its web dashboard and one worker
# until Ctrl-C. If the worker dies, another one is started, as a real server's
# supervisor would do, so you can kill it and watch its job being recovered.
#
# Usage: scripts/start.sh [--no-browser]
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/prepare.sh

worker=""
./build/debug/taskforge api &
api=$!

stop() {
    trap - EXIT INT TERM
    # shellcheck disable=SC2086
    kill $api $worker 2>/dev/null || true
    wait
}
trap stop EXIT
trap 'stop; exit 0' INT TERM

url="http://${TASKFORGE_HTTP_HOST:-127.0.0.1}:${TASKFORGE_HTTP_PORT:-8080}"
sleep 1
kill -0 $api 2>/dev/null || { echo "The API did not start; the reason is above" >&2; exit 1; }
if [ "${1:-}" != --no-browser ]; then
    open "$url" 2>/dev/null || xdg-open "$url" 2>/dev/null || true
fi

while kill -0 $api 2>/dev/null; do
    started=$SECONDS
    ./build/debug/taskforge worker &
    worker=$!
    while kill -0 $worker 2>/dev/null && kill -0 $api 2>/dev/null; do sleep 1; done
    kill -0 $api 2>/dev/null || break
    if ((SECONDS - started < 5)); then
        echo "The worker stopped right after starting; the reason is above" >&2
        exit 1
    fi
    echo "          The worker died. Starting a new one."
done
echo "The API stopped" >&2
exit 1
