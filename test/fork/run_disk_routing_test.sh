#!/usr/bin/env bash
# Player::decodeFile needs the whole plugin. The disposal test uses the null backend.
set -euo pipefail
cd "$(dirname "$0")/../.."
work="$(mktemp -d "$TMPDIR/soloud-routing.XXXXXX")"
trap 'rm -rf "$work"' EXIT
. test/support/engine_sources.sh
flags=(-g)
case "${1:-}" in
  --asan) flags+=(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer) ;;
  --tsan) flags+=(-fsanitize=thread) ;;
esac
platform=linux
libs=(-ldl -lm)
if [[ "$(uname)" == Darwin ]]; then
  platform=apple
  libs+=(-framework AudioUnit -framework AVFoundation)
fi
engine_sources "$platform"
engine_objects "$work" cc c++ "${flags[@]}" -DMA_ENABLE_ONLY_SPECIFIC_BACKENDS -DMA_ENABLE_NULL
c++ -std=c++17 -w -pthread "${flags[@]}" "${ENGINE_INCLUDES[@]}" "${ENGINE_DEFINES[@]}" \
  test/fork/disk_routing_test.cpp "${ENGINE_OBJECTS[@]}" \
  ${PLUGIN_LIBS[@]+"${PLUGIN_LIBS[@]}"} "${libs[@]}" -o "$work/test"
"$work/test" "$work"
