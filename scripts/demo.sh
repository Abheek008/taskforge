#!/usr/bin/env bash
# From a fresh clone to a working demo: prepares everything, then runs the
# orders example. Safe to repeat.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/prepare.sh
./build/debug/taskforge_orders_example
