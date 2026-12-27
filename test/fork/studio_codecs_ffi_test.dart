// The Studio codec functions from Dart: WAV to FLAC and Ogg Opus, and the
// streaming Opus decoder, on worker isolates and without SoLoud.init(). The
// codecs themselves are tested natively (run_studio_codecs_test.sh).
@TestOn('vm')
library;

import 'dart:io';
import 'dart:isolate';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:test/test.dart';

const _rate = 48000;

/// A 24-bit PCM WAV of a sine, [frames] long.
Uint8List _wav24(int frames, int channels) {
  final dataSize = frames * channels * 3;
  final bytes = Uint8List(44 + dataSize + (dataSize.isOdd ? 1 : 0));
  final view = ByteData.sublistView(bytes);
  void tag(int at, String text) => bytes.setAll(at, text.codeUnits);
  tag(0, 'RIFF');
  view.setUint32(4, bytes.length - 8, Endian.little);
  tag(8, 'WAVEfmt ');
  view
    ..setUint32(16, 16, Endian.little)
    ..setUint16(20, 1, Endian.little)
    ..setUint16(22, channels, Endian.little)
    ..setUint32(24, _rate, Endian.little)
    ..setUint32(28, _rate * channels * 3, Endian.little)
    ..setUint16(32, channels * 3, Endian.little)
    ..setUint16(34, 24, Endian.little);
  tag(36, 'data');
  view.setUint32(40, dataSize, Endian.little);
  var at = 44;
  for (var i = 0; i < frames; i++) {
    final v = (math.sin(2 * math.pi * 440 * i / _rate) * 0.5 * 8388608).round();
    for (var c = 0; c < channels; c++) {
      bytes[at++] = v & 0xff;
      bytes[at++] = (v >> 8) & 0xff;
      bytes[at++] = (v >> 16) & 0xff;
    }
  }
  return bytes;
}

/// Total samples per channel in a FLAC file's STREAMINFO.
int _flacFrames(String path) {
  final b = File(path).readAsBytesSync();
  return ((b[21] & 0x0f) << 32) |
      (b[22] << 24) |
      (b[23] << 16) |
      (b[24] << 8) |
      b[25];
}

Matcher _fails(StudioCodecError error) =>
    throwsA(isA<StudioCodecException>().having((e) => e.error, 'error', error));

void main() {
  late Directory dir;
  setUp(() => dir = Directory.systemTemp.createTempSync('studio_codecs'));
  tearDown(() => dir.deleteSync(recursive: true));

  for (final (channels, frames) in [(1, 48001), (2, 48000), (1, 7), (2, 961)]) {
    test('$frames frames, $channels channels, on a worker isolate', () async {
      // Not ASCII: the paths go to the native side as UTF-8.
      final stem = '${dir.path}/Übung_$frames';
      File('$stem.wav').writeAsBytesSync(_wav24(frames, channels));
      final result = await Isolate.run(() {
        studioEncodeWavToFlac('$stem.wav', '$stem.flac');
        studioEncodeWavToOpus('$stem.wav', '$stem.opus');
        final info = studioCountOpusFrames('$stem.opus');
        final decoder = StudioOpusDecoder.open('$stem.opus');
        final samples = <double>[];
        var largest = 0;
        final int openChannels;
        try {
          openChannels = decoder.info.channels;
          while (true) {
            final block = decoder.read(1000);
            if (block.isEmpty) {
              break;
            }
            largest = math.max(largest, block.length);
            samples.addAll(block);
          }
        } finally {
          decoder
            ..close()
            ..close();
        }
        return (
          info: info,
          samples: samples,
          largest: largest,
          openChannels: openChannels,
        );
      });
      expect(_flacFrames('$stem.flac'), frames);
      final info = result.info;
      expect(info.sampleRate, _rate);
      expect(info.channels, channels);
      expect(result.openChannels, channels);
      expect(result.largest, lessThanOrEqualTo(1000 * channels));
      expect(info.preSkip, greaterThan(0));
      expect(info.finalGranule, info.preSkip + frames);
      expect(
        info.rawDecodedFrames - info.preSkip - info.endTrim,
        info.playableFrames,
      );
      expect(info.playableFrames, frames);
      expect(result.samples, hasLength(frames * channels));
      if (frames >= _rate) {
        // Aligned with the source: a shift of a few frames would show here.
        var worst = 0.0;
        for (var i = 4800; i < frames - 4800; i++) {
          final want = math.sin(2 * math.pi * 440 * i / _rate) * 0.5;
          worst = math.max(worst, (result.samples[i * channels] - want).abs());
        }
        expect(worst, lessThan(0.02));
      }
    });
  }

  test('errors tell the causes apart', () {
    final wav = '${dir.path}/a.wav';
    final opus = '${dir.path}/a.opus';
    final flac = '${dir.path}/a.flac';
    File(wav).writeAsBytesSync(_wav24(4800, 2));

    expect(
      () => studioEncodeWavToFlac('', flac),
      _fails(StudioCodecError.invalidArgument),
    );
    expect(
      () => studioEncodeWavToFlac(wav, wav),
      _fails(StudioCodecError.invalidArgument),
    );
    expect(File(wav).lengthSync(), 44 + 4800 * 6);
    expect(
      () => studioEncodeWavToFlac('${dir.path}/none.wav', flac),
      _fails(StudioCodecError.io),
    );
    expect(
      () => studioEncodeWavToOpus(wav, '${dir.path}/none/a.opus'),
      _fails(StudioCodecError.io),
    );
    expect(
      () => studioEncodeWavToFlac(wav, flac, bitsPerSample: 16),
      _fails(StudioCodecError.unsupported),
    );
    expect(
      () => studioCountOpusFrames(wav),
      _fails(StudioCodecError.damagedAudio),
    );

    studioEncodeWavToOpus(wav, opus);
    final bytes = File(opus).readAsBytesSync();
    File(opus).writeAsBytesSync(bytes.sublist(0, bytes.length ~/ 2));
    expect(
      () => studioCountOpusFrames(opus),
      throwsA(isA<StudioCodecException>()),
    );
  });

  test('an existing output is refused and left as it was', () {
    final wav = File('${dir.path}/existing.wav')
      ..writeAsBytesSync(_wav24(4800, 1));
    final original = wav.readAsBytesSync();
    final link = '${dir.path}/existing_link.wav';
    Link(link).createSync(wav.path);
    for (final output in [wav.path, '${dir.path}/./existing.wav', link]) {
      expect(
        () => studioEncodeWavToFlac(wav.path, output),
        _fails(StudioCodecError.invalidArgument),
      );
      expect(
        () => studioEncodeWavToOpus(wav.path, output),
        _fails(StudioCodecError.invalidArgument),
      );
      expect(wav.readAsBytesSync(), original);
    }
  });

  test('a closed decoder refuses to read', () {
    final wav = '${dir.path}/a.wav';
    final opus = '${dir.path}/a.opus';
    File(wav).writeAsBytesSync(_wav24(4800, 1));
    studioEncodeWavToOpus(wav, opus);
    final decoder = StudioOpusDecoder.open(opus)..close();
    expect(() => decoder.read(100), _fails(StudioCodecError.invalidArgument));
  });
}
