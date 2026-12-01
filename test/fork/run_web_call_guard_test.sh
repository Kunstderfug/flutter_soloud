#!/bin/bash
# Safari float-argument call guard (web/flutter_soloud_call_guard.js).
#
# In Safari, dart2wasm's strict-mode trampolines tail-call
# `Module_soloud._xxx`, and JavaScriptCore can then pass f32/f64 arguments to
# the wasm export wrong (1.0 as 0; seen with JavaScriptCore 22625.2.8.11.9,
# Safari 27.2), so for example
# setGlobalVolume(1) sets 0 and the app is silent. The guard wraps each wasm
# export that takes arguments so the final JS-to-wasm call is not a tail call.
#
# 1. node: the guard on the real single-threaded glue and an Asyncify-shaped
#    module, and the compiled init_soloud.js (guard applied before
#    `self.Module_soloud` is published; a missing guard script rejects
#    `flutter_soloud_ready`). Needs node.
# 2. jsc: a dart2wasm program (web_call_guard/main.dart) calls a small wasm
#    module through the same trampoline shape 300000 times per signature.
#    Unguarded it is printed for information (it shows the bug where this jsc
#    has it); guarded it must be clean. Needs dart and macOS's jsc.
#
# Prints SKIPPED when node or jsc is missing. Run from the flutter_soloud
# repository root. Extra arguments (--asan, --tsan) are ignored.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

DIR=test/fork/web_call_guard
OUT="${TMPDIR:-/tmp}/flutter_soloud_call_guard"
JSC="${JSC:-/System/Library/Frameworks/JavaScriptCore.framework/Versions/A/Helpers/jsc}"
DART="${DART:-dart}"

if ! command -v node > /dev/null; then
    echo "SKIPPED: node not found"
    exit 0
fi
node "$DIR/node_contract.cjs" web

if [ ! -x "$JSC" ]; then
    echo "SKIPPED: jsc not found (macOS only); the node checks above passed"
    exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT"
"$DART" compile wasm -O2 "$DIR/main.dart" -o "$OUT/main.wasm"

echo "-- unguarded (information only) --"
"$JSC" -m "$DIR/jsc_float_calls.mjs" -- raw "$OUT" || true

echo "-- guarded --"
"$JSC" web/flutter_soloud_call_guard.js -m "$DIR/jsc_float_calls.mjs" -- guard "$OUT" | tee "$OUT/guard.txt"
grep -q '^RESULT guard totalBad=0 CLEAN$' "$OUT/guard.txt"
