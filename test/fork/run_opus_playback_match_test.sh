#!/usr/bin/env bash
# Build and run opus_playback_match_test.cpp: SoLoud's Ogg Opus playback against
# the decoder of the offline export. Needs libogg, libvorbis, opus and flac from
# Homebrew. Uses the null backend, so no audio device.
# Pass --asan or --tsan to build with sanitizers.
set -euo pipefail
repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
flags=(-O2)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac
xiph=()
for library in libogg libvorbis opus flac; do
  prefix="$(brew --prefix "$library")"
  xiph+=(-I "$prefix/include" -L "$prefix/lib")
done
# <opus.h>, as the plugin's own copy is included.
xiph+=(-I "$(brew --prefix opus)/include/opus")

work="$TMPDIR/soloud_opus_playback_match_test"
rm -rf "$work"
mkdir -p "$work/files"
trap 'rm -rf "$work"' EXIT
soloud="$repo_root/src/soloud/src"
c++ -std=c++17 -Wall -pthread "${flags[@]}" -DWITH_NULL "${xiph[@]}" \
  -I "$repo_root/src" -I "$repo_root/src/soloud/include" \
  -I "$repo_root/src/native_decoder" \
  "$repo_root/test/fork/opus_playback_match_test.cpp" \
  "$repo_root/src/capture/opus_file_decoder.cpp" \
  "$repo_root/src/capture/studio_file.cpp" \
  "$soloud"/core/*.cpp \
  "$soloud"/audiosource/wav/{soloud_wav,soloud_wavstream,dr_impl,mb_ogg}.cpp \
  "$repo_root/src/audiobuffer/mp3_stream_decoder.cpp" \
  "$soloud/backend/null/soloud_null.cpp" \
  -lvorbisfile -lvorbis -logg -lopus -lFLAC -o "$work/test"
"$work/test" "$work/files"
