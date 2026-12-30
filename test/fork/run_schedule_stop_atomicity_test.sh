#!/bin/bash
# Null backend only. Run with --asan for address and undefined behaviour checks.
set -euo pipefail
cd "$(dirname "$0")/../.."
out="${TMPDIR:-/tmp}/schedule_stop_atomicity_test"
flags=(-O2)
if [[ ${1:-} == --asan ]]; then
    flags=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer)
    out="${out}_asan"
    shift
fi
c++ -std=c++17 "${flags[@]}" -pthread -DWITH_NULL -I src/soloud/include \
    test/fork/schedule_stop_atomicity_test.cpp src/soloud/src/core/*.cpp \
    src/soloud/src/backend/null/soloud_null.cpp -o "$out"
"$out" "$@"
