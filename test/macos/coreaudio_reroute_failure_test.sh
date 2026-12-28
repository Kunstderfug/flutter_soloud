#!/bin/bash
# fork: the output captureMonitorState() reports while miniaudio reroutes the
# engine on CoreAudio, and after a reroute that failed (macOS): builds
# test/macos/coreaudio_reroute_failure_test.mm, which includes the miniaudio
# backend, with the rest of the engine and runs it.
#
#   test/macos/coreaudio_reroute_failure_test.sh [--strict]
#
# Platform: macOS with an output device (plays silence). The Mac's audio
# settings are not touched.

set -e
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"
if [ "$(uname -s)" != "Darwin" ]; then
    echo "SKIPPED: macOS only"
    exit 0
fi
MACOS_TEST_INCLUDES_BACKEND=1
. test/support/macos_engine_test.sh
macos_engine_test coreaudio_reroute_failure_test "$@"
