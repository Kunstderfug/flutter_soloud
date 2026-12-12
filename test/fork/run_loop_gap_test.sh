#!/bin/bash
# Build and run the standalone loop-gap tests: exact source frames, an exact
# count of silent frames between two loops, then the loop start again. Uses
# the null backend, so no audio hardware is needed. Wav's OS decoder fallback
# is stubbed in the test. Run from the flutter_soloud repository root.

set -e

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

OUT="${TMPDIR:-/tmp}/loop_gap_test"

c++ -std=c++17 -O2 -Wall -Wextra -pthread -ffp-contract=off \
    -DWITH_NULL -DSOLOUD_TEST -DNO_XIPH_LIBS \
    -I src/soloud/include \
    -I src/soloud/src/audiosource/wav \
    -I src/native_decoder \
    -o "$OUT" \
    test/fork/loop_gap_test.cpp \
    src/soloud/src/core/*.cpp \
    src/soloud/src/audiosource/wav/soloud_wav.cpp \
    src/soloud/src/audiosource/wav/dr_impl.cpp \
    src/audiobuffer/mp3_stream_decoder.cpp \
    src/soloud/src/backend/null/soloud_null.cpp

"$OUT"
