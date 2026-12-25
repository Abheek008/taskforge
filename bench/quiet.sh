#!/usr/bin/env bash
# Waits until no other program is using much of the processor, for up to ten
# minutes. macOS likes to index files and analyse photos when it looks idle.
#
# QUIET_IGNORE='name|name' ignores programs that have to stay open.
expected='docker|virtualization|taskforge|/ps$|WindowServer'"${QUIET_IGNORE:+|$QUIET_IGNORE}"
for _ in $(seq 120); do
    busy=$(ps -Ao %cpu=,comm= -r 2>/dev/null | grep -viE "$expected" |
           awk '$1 > 30 {print $1 "% " $2; exit}')
    [ -z "$busy" ] && exit 0
    sleep 5
done
echo "measuring although this is busy: $busy" >&2
