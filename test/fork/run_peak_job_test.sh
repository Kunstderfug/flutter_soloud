#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
: "${TMPDIR:?Set TMPDIR to a directory on DEV}"
prefix="$(brew --prefix flac)"
flags=(-O2)
if [[ "${1:-}" == --asan ]]; then
  flags=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
fi
binary="$TMPDIR/soloud_peak_job_test"
c++ -std=c++17 -Wall -Wextra -Werror -pthread -DSOLOUD_PEAK_TESTING "${flags[@]}" \
  -I "$prefix/include" -L "$prefix/lib" -lFLAC \
  "$repo_root/test/fork/peak_job_test.cpp" \
  "$repo_root/src/fork/peak_job.cpp" "$repo_root/src/fork/peak_reducer.cpp" \
  -o "$binary"
"$binary" "$TMPDIR/soloud_peak_fixtures"
# Check the bit-pattern NaN path under the flags used by Windows /fp:fast.
c++ -std=c++17 -Wall -Wextra -Werror -pthread -DSOLOUD_PEAK_TESTING "${flags[@]}" -ffast-math \
  -I "$prefix/include" -L "$prefix/lib" -lFLAC \
  "$repo_root/test/fork/peak_job_test.cpp" \
  "$repo_root/src/fork/peak_job.cpp" "$repo_root/src/fork/peak_reducer.cpp" \
  -o "$binary-fast"
"$binary-fast" "$TMPDIR/soloud_peak_fixtures_fast"
c++ -std=c++17 -Wall -Wextra -Werror -pthread -DNO_XIPH_LIBS "${flags[@]}" \
  "$repo_root/test/fork/peak_job_no_xiph_test.cpp" \
  "$repo_root/src/fork/peak_job.cpp" "$repo_root/src/fork/peak_reducer.cpp" \
  -o "$binary-no-xiph"
"$binary-no-xiph"
