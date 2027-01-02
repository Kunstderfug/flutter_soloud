#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work="$(mktemp -d "$TMPDIR/soloud-media.XXXXXX")"
trap 'rm -rf "$work"' EXIT
flags=(-O2)
case "${1:-}" in
  --asan) flags=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all) ;;
  --tsan) flags=(-O1 -g -fsanitize=thread) ;;
esac
platform=()
if [[ "$(uname)" == Darwin ]]; then
  platform=(src/native_stream/native_stream_decoder_apple.cpp -framework AudioToolbox -framework CoreFoundation)
fi
ffmpeg -loglevel error -f lavfi -i 'sine=frequency=437:duration=3' -ac 2 -ar 44100 \
  -c:a libmp3lame -reservoir 0 -b:a 128k "$work/tone.mp3"
ffmpeg -loglevel error -f lavfi -i 'sine=frequency=437:duration=32' -ac 2 -ar 44100 \
  -c:a libmp3lame -b:a 64k "$work/reservoir.mp3"
ffmpeg -loglevel error -f lavfi -i 'sine=duration=1' -c:a mp2 -f mp2 "$work/audio.mp2"
printf 'ID3\004\000\000\000\000\000\000' > "$work/tagged.mp2"
cat "$work/audio.mp2" >> "$work/tagged.mp2"
ffmpeg -loglevel error -f lavfi -i 'sine=duration=1' -c:a alac "$work/tone.m4a"
python3 - "$work" <<'PY'
from pathlib import Path
import sys
root = Path(sys.argv[1])
data = bytearray((root/'tone.m4a').read_bytes())
i = data.index(b'elst')
assert data[i+4] == 0 and int.from_bytes(data[i+16:i+20], 'big') == 0
mvhd = data.index(b'mvhd')
scale = int.from_bytes(data[mvhd+16:mvhd+20], 'big')
data[i+12:i+16] = (scale // 2).to_bytes(4,'big')
(root/'trim.m4a').write_bytes(data)
# Keep mdat and the sample offsets intact while varying one import fact.
moov = data.index(b'moov') - 4
trak = data.index(b'trak') - 4
assert moov > data.index(b'mdat')
track = data[trak:trak+int.from_bytes(data[trak:trak+4], 'big')]
for name, extra in [('audio', track), ('video', track.replace(b'soun', b'vide')),
                    ('mvex', b'\0\0\0\x08mvex')]:
    mutated = data + extra
    mutated[moov:moov+4] = (len(mutated) - moov).to_bytes(4, 'big')
    (root/(name+'.m4a')).write_bytes(mutated)
for name, offset, value in [('rate', i+20, 65537), ('empty', i+16, 0xffffffff),
                            ('multiple', i+8, 2)]:
    mutated = data.copy()
    mutated[offset:offset+4] = value.to_bytes(4, 'big')
    (root/(name+'.m4a')).write_bytes(mutated)
(root/'protected.m4a').write_bytes(data.replace(b'alac', b'enca', 1))
(root/'fragment.m4a').write_bytes(data + b'\0\0\0\x08moof')
PY
c++ -std=c++17 -pthread -Wall -Wextra -DSTUDIO_MEDIA_TEST -I src -I src/soloud/include \
  "${flags[@]}" test/fork/studio_media_decoder_test.cpp src/fork/studio_media_decoder.cpp \
  src/soloud/src/core/soloud_file.cpp src/native_stream/m4a_gapless.cpp \
  ${platform[@]+"${platform[@]}"} -o "$work/test"
"$work/test" "$work"
