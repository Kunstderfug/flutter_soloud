#!/usr/bin/env bash
# Build and run studio_codecs_test.cpp, then the check of a build without the
# Xiph and WavPack libraries. Needs libogg, opus and flac from Homebrew;
# WavPack is the copy in src/wavpack.
# Pass --asan or --tsan to build with sanitizers.
set -euo pipefail
repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
flags=(-O2)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac
xiph=()
for library in libogg opus flac; do
  prefix="$(brew --prefix "$library")"
  xiph+=(-I "$prefix/include" -L "$prefix/lib")
done
common=(-std=c++17 -Wall -Wextra -Werror -pthread
  -DFLUTTER_SOLOUD_CAPTURE_TESTING -I "$repo_root/src")
sources=()
for name in capture_mirror capture_processing capture_writer flac_file_encoder \
  opus_file_decoder opus_file_encoder studio_file wav_file wavpack_capture_encoder; do
  sources+=("$repo_root/src/capture/$name.cpp")
done
sources+=("$repo_root/src/fork/studio_codecs.cpp")

work="$TMPDIR/soloud_studio_codecs_test"
rm -rf "$work"
mkdir -p "$work/files"
trap 'rm -rf "$work"' EXIT
mkdir "$work/wavpack"
(cd "$work/wavpack" && cc "${flags[@]}" -w -I "$repo_root/src/wavpack/include" \
  -c "$repo_root"/src/wavpack/src/*.c)
c++ "${common[@]}" "${flags[@]}" "${xiph[@]}" \
  "$repo_root/test/fork/studio_codecs_test.cpp" "${sources[@]}" \
  "$work"/wavpack/*.o -logg -lopus -lFLAC -o "$work/test" &
build=$!
c++ "${common[@]}" "${flags[@]}" -DNO_XIPH_LIBS -DNO_WAVPACK_LIBS \
  "$repo_root/test/fork/studio_codecs_no_xiph_test.cpp" "${sources[@]}" \
  -o "$work/test-no-xiph"
wait "$build"
"$work/test" "$work/files"
"$work/test-no-xiph"
echo "studio_codecs_no_xiph_test: PASS"
