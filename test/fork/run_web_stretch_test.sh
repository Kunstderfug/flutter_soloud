#!/bin/bash
# Web time stretch (src/fork/fork_stretch_web.cpp, lib/fork_stretch.dart) on
# the committed single- and multi-threaded web modules in web/.
#
# 1. node: the raw gphil_stretch_* ABI (web_stretch/node_stretch.cjs):
#    a full cycle, argument and overflow checks, independent stretches, the
#    32-stretch and 256 MiB limits, heap growth, and an exhausted 2 GiB heap
#    that refuses instead of aborting.
# 2. dart: ForkStretch compiled with dart2js and dart2wasm
#    (web_stretch/main.dart, run by web_stretch/node_dart.cjs): readiness
#    while the module loads, a missing export, another api version, the
#    Dart-side checks, heap growth, the limit, dispose.
#
# Rebuild web/ first (web/compile_wasm.sh) after changing the C++ side.
# Prints SKIPPED when node or dart is missing. Run from the flutter_soloud
# repository root. Extra arguments (--asan, --tsan) are ignored.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

DIR=test/fork/web_stretch
OUT="${TMPDIR:-/tmp}/flutter_soloud_web_stretch"
DART="${DART:-dart}"
FLAVORS=(libflutter_soloud_plugin libflutter_soloud_plugin_mt)

if ! command -v node > /dev/null; then
    echo "SKIPPED: node not found"
    exit 0
fi
node "$DIR/node_stretch.cjs" web "${FLAVORS[@]}"

if ! command -v "$DART" > /dev/null; then
    echo "SKIPPED: dart not found; the node checks above passed"
    exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT/js" "$OUT/wasm"
"$DART" compile js -O2 "$DIR/main.dart" -o "$OUT/js/main.js"
"$DART" compile wasm -O2 "$DIR/main.dart" -o "$OUT/wasm/main.wasm"

for compiled in "$OUT/js/main.js" "$OUT/wasm/main.wasm"; do
    for flavor in "${FLAVORS[@]}"; do
        echo "-- $flavor, $(basename "$compiled") --"
        node "$DIR/node_dart.cjs" web "$flavor" "$compiled" | tee "$OUT/result.txt"
        grep -q '^RESULT dart stretch PASS$' "$OUT/result.txt"
    done
done
