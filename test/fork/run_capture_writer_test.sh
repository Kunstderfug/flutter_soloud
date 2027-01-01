#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
binary="${TMPDIR:-/tmp}/flutter_soloud_capture_writer_test"

flags=(-O2)
case "${1:-}" in
  --asan) flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer) ;;
  --tsan) flags=(-g -O1 -fsanitize=thread) ;;
esac
c++ -std=c++17 "${flags[@]}" -Wall -Wextra -Werror \
  -DFLUTTER_SOLOUD_CAPTURE_TESTING \
  -DNO_XIPH_LIBS \
  -DNO_WAVPACK_LIBS \
  -I "$repo_root/src" \
  "$repo_root/test/fork/capture_writer_test.cpp" \
  "$repo_root/src/capture/capture_processing.cpp" \
  "$repo_root/src/capture/capture_writer.cpp" \
  "$repo_root/src/capture/capture_mirror.cpp" \
  "$repo_root/src/capture/flac_file_encoder.cpp" \
  "$repo_root/src/capture/opus_file_encoder.cpp" \
  "$repo_root/src/capture/studio_file.cpp" \
  "$repo_root/src/capture/wavpack_capture_encoder.cpp" \
  -o "$binary"

"$binary"
echo "capture_writer_test: PASS"
