#!/usr/bin/env bash
# Build and run capture_monitor_test.cpp: the whole plugin on miniaudio's
# null backend. No audio device, no Xiph libraries and no WavPack needed.
# Pass --asan or --tsan to build with sanitizers. Builds and runs it once more
# with -ffast-math, which Windows builds use the equivalent of (/fp:fast).
# --fast-math does only that.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
if [ $# -eq 0 ]; then
  "$PWD/test/fork/run_capture_monitor_test.sh" --plain
  exec "$PWD/test/fork/run_capture_monitor_test.sh" --fast-math
fi
flags=(-O1)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --fast-math) flags=(-O2 -ffast-math) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac
. test/support/engine_sources.sh
plugin_sources
# The test includes capture_session.cpp and the miniaudio backend itself.
sources=()
for source in "${PLUGIN_SOURCES[@]}"; do
  [ "$source" == "src/capture/capture_session.cpp" ] || sources+=("$source")
done

work="$TMPDIR/soloud_capture_monitor_test"
rm -rf "$work"
mkdir -p "$work/files" "$work/c"
trap 'rm -rf "$work"' EXIT
cc -std=gnu99 "${flags[@]}" -w -I src/pffft -c src/pffft/pffft.c \
  -o "$work/c/pffft.o"
compile=(c++ -std=c++17 -w -pthread "${flags[@]}"
  -DWITH_MINIAUDIO -DWITH_NULL
  -DMA_ENABLE_ONLY_SPECIFIC_BACKENDS -DMA_ENABLE_NULL
  -DNO_XIPH_LIBS -DFLUTTER_SOLOUD_CAPTURE_TESTING
  -DSOLOUD_LIFECYCLE_TEST_HOOKS
  "${PLUGIN_INCLUDES[@]}")
mkdir "$work/cpp"
printf '%s\n' test/fork/capture_monitor_test.cpp "${sources[@]}" \
  src/soloud/src/backend/null/soloud_null.cpp |
  OBJECTS="$work/cpp" xargs -n 1 -P 6 bash -c \
    'source="${!#}"; exec "${@:1:$#-1}" -c "$source" -o "$OBJECTS/${source//\//_}.o"' \
    compile "${compile[@]}"
c++ -pthread "${flags[@]}" "$work"/c/*.o "$work"/cpp/*.o \
  ${PLUGIN_LIBS[@]+"${PLUGIN_LIBS[@]}"} -ldl -lm -o "$work/test"
"$work/test" "$work/files"
