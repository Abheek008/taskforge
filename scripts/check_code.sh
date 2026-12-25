#!/usr/bin/env bash
# Checks formatting and looks for likely bugs, as CI does.
#
# Usage: scripts/check_code.sh [--fix]     --fix formats the code instead of checking
# Needs clang-format and clang-tidy 18, and a configured debug build. Set
# CLANG_FORMAT and CLANG_TIDY if they have other names.
set -euo pipefail
cd "$(dirname "$0")/.."
format=${CLANG_FORMAT:-clang-format-18}
tidy=${CLANG_TIDY:-clang-tidy-18}
sources=$(git ls-files -co --exclude-standard '*.cpp' '*.h')

if [ "${1:-}" = --fix ]; then
    echo "$sources" | xargs "$format" -i
    exit
fi
echo "$sources" | xargs "$format" --dry-run --Werror
echo "Formatting is right"

cmake --preset debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null
extra=()
if [ "$(uname)" = Darwin ]; then extra=(--extra-arg=-isysroot "--extra-arg=$(xcrun --show-sdk-path)"); fi
echo "$sources" | grep -E '^(src|examples|bench)/.*\.cpp$' |
    xargs -P 4 -n 1 "$tidy" -p build/debug --quiet ${extra[@]+"${extra[@]}"} 2>/dev/null
echo "No likely bugs found"
