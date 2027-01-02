@TestOn('vm')
library;

import 'dart:io';
import 'dart:isolate';
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:test/test.dart';

void main() {
  late Directory dir;
  late int token;
  late String path;
  setUp(() {
    dir = Directory.systemTemp.createTempSync('media_decoder');
    token = StudioMediaDecoder.createToken();
    path = '${dir.path}/silence.mp3';
    final bytes = Uint8List(417 * 9);
    for (var i = 0; i < 9; ++i) {
      bytes.setAll(i * 417, [0xff, 0xfb, 0x90, 0]);
    }
    bytes
      ..setAll(36, 'Xing'.codeUnits)
      ..setAll(44, 'LAME'.codeUnits)
      ..[65] = 0x24;
    File(path).writeAsBytesSync(bytes);
  });
  tearDown(() {
    StudioMediaDecoder.close(token);
    dir.deleteSync(recursive: true);
  });

  Matcher error(StudioCodecError code) =>
      isA<StudioCodecException>().having((e) => e.error, 'error', code);

  test('a worker opens a token and reads gapless MP3 samples', () async {
    final info = await Isolate.run(
      () => StudioMediaDecoder.openToken(
        token,
        path,
        StudioMediaFormat.mp3,
        buildSeekTable: true,
      ),
    );
    expect(info.format, StudioMediaFormat.mp3);
    expect(info.sampleRate, 44100);
    expect(info.channels, 2);
    expect(info.totalFrames, 8111);
    final batch = StudioMediaDecoder.read(token, 32768);
    expect(batch.frames, 8111);
    expect(batch.samples, hasLength(16222));
    expect(batch.skippedMp3Frames, 0);
    expect(StudioMediaDecoder.read(token, 4, seekFrame: 8110).frames, 1);
    expect(StudioMediaDecoder.read(token, 1).frames, 0);
    expect(
      () => StudioMediaDecoder.read(token, 32769),
      throwsA(error(StudioCodecError.invalidArgument)),
    );
  });

  test('cancel before open and repeated close retire the token', () {
    StudioMediaDecoder.cancel(token);
    expect(
      () => StudioMediaDecoder.openToken(token, path, StudioMediaFormat.mp3),
      throwsA(error(StudioCodecError.cancelled)),
    );
    StudioMediaDecoder.close(token);
    expect(
      () => StudioMediaDecoder.read(token, 1),
      throwsA(error(StudioCodecError.cancelled)),
    );
  });
}
