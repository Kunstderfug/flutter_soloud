#!/bin/bash
# Mixer-driven group pause alignment, including a real ticking RELEASED PCM
# BufferStream. Null backend only; no device, Flutter, assets or wall clock.
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"
SANITIZER=()
OUT="${GROUP_PAUSE_TEST_OUT:-${TMPDIR:?}/group_pause_alignment_test}"
if [ "${1:-}" = "--asan" ]; then
    SANITIZER=(-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
    OUT="${OUT}_asan"
    shift
fi
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
. test/support/plugin_build.sh
plugin_build "$OUT" test/fork/group_pause_alignment_test.cpp \
    -DWITH_NULL src/soloud/src/backend/null/soloud_null.cpp
"$OUT" "$@"
