#!/bin/bash
# The atomic voice-group handoff on the mixer's output (RELEASED streams on a
# shared bus, with split commands as the failing control), then through the C
# export. Null backends only; no device, Flutter, assets or wall clock.
#   test/fork/run_voice_group_handoff_test.sh [--asan] [case]
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"
SANITIZER=()
OUT="${VOICE_GROUP_HANDOFF_TEST_OUT:-${TMPDIR:?}/voice_group_handoff_test}"
if [ "${1:-}" = "--asan" ]; then
    SANITIZER=(-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
    OUT="${OUT}_asan"
    shift
fi
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
. test/support/plugin_build.sh
plugin_build "$OUT" test/fork/voice_group_handoff_test.cpp \
    -DMA_ENABLE_ONLY_SPECIFIC_BACKENDS -DMA_ENABLE_NULL \
    -DWITH_NULL src/soloud/src/backend/null/soloud_null.cpp
"$OUT" "$@"
