#!/bin/bash
# Build and run voice_envelope_test.cpp: the whole plugin on null backends. No
# device, Flutter, assets or wall clock. Pass --asan or --tsan to build with
# sanitizers. Without one it builds and runs twice, the second time with
# -ffast-math, which Windows builds use the equivalent of (/fp:fast).
# --fast-math does only that.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
  --fast-math) flags=(-O2 -ffast-math) ;;
  --plain) flags=(-O2) ;;
  *)
    "$PWD/test/fork/run_voice_envelope_test.sh" --plain "$@"
    exec "$PWD/test/fork/run_voice_envelope_test.sh" --fast-math "$@"
    ;;
esac
shift
. test/support/engine_sources.sh
plugin_sources
work="$(mktemp -d "$TMPDIR/voice_envelope_test.XXXXXX")"
trap 'rm -rf "$work"' EXIT
cc -std=gnu99 "${flags[@]}" -w -I src/pffft -c src/pffft/pffft.c -o "$work/pffft.o"
compile=(c++ -std=c++17 -w -pthread "${flags[@]}"
  -DWITH_MINIAUDIO -DWITH_NULL -DNO_XIPH_LIBS "${PLUGIN_INCLUDES[@]}")
printf '%s\n' test/fork/voice_envelope_test.cpp "${PLUGIN_SOURCES[@]}" \
  src/soloud/src/backend/miniaudio/soloud_miniaudio.cpp \
  src/soloud/src/backend/null/soloud_null.cpp |
  OBJECTS="$work" xargs -n 1 -P 6 bash -c \
    'source="${!#}"; exec "${@:1:$#-1}" -c "$source" -o "$OBJECTS/${source//\//_}.o"' \
    compile "${compile[@]}"
libs=()
if [ "$(uname)" == "Darwin" ]; then
  libs=(-framework CoreAudio -framework AudioUnit -framework AVFoundation)
fi
c++ -pthread "${flags[@]}" "$work"/*.o ${PLUGIN_LIBS[@]+"${PLUGIN_LIBS[@]}"} \
  ${libs[@]+"${libs[@]}"} -ldl -lm -o "$work/test"
"$work/test" "$@"
