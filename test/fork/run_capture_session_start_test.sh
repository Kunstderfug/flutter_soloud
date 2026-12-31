#!/usr/bin/env bash
# Run capture_channel_routing_test.cpp and capture_session_start_test.cpp: the whole plugin on miniaudio's
# null backend, with the WavPack copy in src/wavpack as the mirror's codec. No
# audio device and no Xiph libraries needed.
# Pass --asan or --tsan to build with sanitizers.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
flags=(-O1)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac
. test/support/engine_sources.sh
plugin_sources
includes=()
for flag in "${PLUGIN_INCLUDES[@]}"; do
  [ "$flag" == "-DNO_WAVPACK_LIBS" ] || includes+=("$flag")
done
# Each test includes this one itself.
sources=()
for source in "${PLUGIN_SOURCES[@]}"; do
  [ "$source" == "src/capture/capture_session.cpp" ] || sources+=("$source")
done

repo_root="$PWD"
work="$TMPDIR/soloud_capture_session_start_test"
rm -rf "$work"
mkdir -p "$work/files" "$work/c"
trap 'rm -rf "$work"' EXIT
cc -std=gnu99 "${flags[@]}" -w -I src/pffft -c src/pffft/pffft.c \
  -o "$work/c/pffft.o"
(cd "$work/c" && cc "${flags[@]}" -w -I "$repo_root/src/wavpack/include" \
  -c "$repo_root"/src/wavpack/src/*.c)
compile=(c++ -std=c++17 -w -pthread "${flags[@]}"
  -DWITH_MINIAUDIO -DWITH_NULL
  -DMA_ENABLE_ONLY_SPECIFIC_BACKENDS -DMA_ENABLE_NULL
  -DNO_XIPH_LIBS -DFLUTTER_SOLOUD_CAPTURE_TESTING
  "${includes[@]}")
mkdir "$work/cpp"
printf '%s\n' "${sources[@]}" \
  src/soloud/src/backend/miniaudio/soloud_miniaudio.cpp \
  src/soloud/src/backend/null/soloud_null.cpp |
  OBJECTS="$work/cpp" xargs -n 1 -P 6 bash -c \
    'source="${!#}"; exec "${@:1:$#-1}" -c "$source" -o "$OBJECTS/${source//\//_}.o"' \
    compile "${compile[@]}"
for test in capture_channel_routing_test capture_session_start_test; do
  "${compile[@]}" -c "test/fork/$test.cpp" -o "$work/session.o"
  c++ -pthread "${flags[@]}" "$work/session.o" "$work"/c/*.o "$work"/cpp/*.o \
    ${PLUGIN_LIBS[@]+"${PLUGIN_LIBS[@]}"} -ldl -lm -o "$work/test"
  "$work/test" "$work/files"
done
