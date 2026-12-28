#!/usr/bin/env bash
# Build and run large_wav_test.cpp: WAV files past 2 GiB, 4 GiB, 2^31 and 2^32
# frames, written and read by the capture code and played by WavStream. The
# files are up to 17 GB long but sparse, so they take almost no room: TMPDIR has
# to be on a file system with holes (APFS, ext4, XFS). No audio device and no
# Xiph libraries needed.
# Pass --asan or --tsan to build with sanitizers.
#
# Verified on macOS (arm64): plain, --asan and --tsan. Not built on Windows,
# where the test's own file calls (pwrite, ftruncate, funopen) do not exist.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
flags=(-O2)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac

work="$TMPDIR/soloud_large_wav_test"
rm -rf "$work"
mkdir -p "$work/files" "$work/playback" "$work/objects"
trap 'wait; rm -rf "$work"' EXIT
compile=(c++ -std=c++17 -Wall -Wextra -Wno-unused-parameter -pthread "${flags[@]}"
  -DWITH_NULL -DSOLOUD_LIFECYCLE_TEST_HOOKS -DNO_XIPH_LIBS
  -I src -I src/soloud/include -I src/soloud/src/audiosource/wav)
printf '%s\n' test/fork/large_wav_test.cpp src/soloud/src/core/*.cpp \
  src/soloud/src/audiosource/wav/{soloud_wavstream,dr_impl,mb_ogg}.cpp \
  src/audiobuffer/mp3_stream_decoder.cpp \
  src/soloud/src/backend/null/soloud_null.cpp \
  src/device_lifecycle_test_hooks.cpp \
  src/capture/{studio_file,wav_file}.cpp |
  OBJECTS="$work/objects" xargs -n 1 -P 6 bash -c \
    'source="${!#}"; exec "${@:1:$#-1}" -c "$source" -o "$OBJECTS/${source//\//_}.o"' \
    compile "${compile[@]}"
c++ -pthread "${flags[@]}" "$work"/objects/*.o -o "$work/test"
# The two parts use files of their own, so they run side by side.
"$work/test" files "$work/files" &
files=$!
"$work/test" playback "$work/playback"
wait "$files"
