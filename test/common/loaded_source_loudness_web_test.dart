// Loaded-source loudness on real file loads in the browser, with the real
// WASM engine. On the web SoLoud.loadMem and loadUrl never make a Wav: MP3,
// FLAC, Ogg, Opus and WAV bytes go to a PRESERVED BufferType.auto stream,
// which setDataIsEnded() decodes in full before it returns; M4A/MP4/AAC go
// through the browser's decoder into a PRESERVED f32 stream (lib/src/
// soloud.dart, _loadMemWeb). Both must measure.
//
// Checks: loadMem and loadUrl of sample-MP3.mp3 and sample-FLAC.flac measure
// the whole file (bins for its full duration) with powers that match the
// native measurement of the same decoded file (the goldens printed by the
// `decoded` scenario of test/fork/loaded_source_loudness_test.cpp); validity
// is current, unsupported after a reset, changed once refilled or disposed;
// the other loadable formats measure too.
//
// This is format and timing evidence about the measurement; it says nothing
// about how anything using it sounds.
//
// Fixtures from example/assets/audio, sent by test/support/web_hybrid/
// (asset_bytes.dart for loadMem, loader_server.dart for loadUrl).
//
// Browser only:
//   ./test/support/web_tests.sh [--wasm] test/common/loaded_source_loudness_web_test.dart
@TestOn('browser')
@Tags(['device'])
library;

import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

/// Bins of the native measurement of the same decoded files (44.1 kHz
/// stereo, 661500 frames, 150 bins), by bin index.
const _golden = <String, Map<int, double>>{
  'sample-MP3.mp3': {
    5: 0.01200759368,
    40: 0.01499866684,
    75: 0.02016867284,
    110: 0.01236350313,
    148: 0.008856857995,
  },
  'sample-FLAC.flac': {
    5: 0.01465714894,
    40: 0.01835740486,
    75: 0.02474148918,
    110: 0.01521530614,
    148: 0.01088117791,
  },
};

void main() {
  setUpEngineTests(globalVolume: 0);
  final soloud = SoLoud.instance;
  late String base;
  late Map<String, Uint8List> bytes;

  setUpAll(() async {
    final server = spawnHybridUri('../support/web_hybrid/loader_server.dart');
    base = 'http://127.0.0.1:${(await server.stream.first as num).toInt()}';
    final assets = spawnHybridUri('../support/web_hybrid/asset_bytes.dart');
    final names = [
      ..._golden.keys,
      'sample-OPUS.opus',
      'sample-vorbis.ogg',
      'sample-WAV.wav',
      'sample-AAC.m4a',
    ];
    assets.sink.add(names);
    final answer = (await assets.stream.first as Map).cast<String, Object?>();
    bytes = {
      for (final n in names)
        // Under dart2wasm the channel's numbers arrive as doubles.
        n: Uint8List.fromList([
          for (final e in answer[n]! as List) (e as num).toInt(),
        ]),
    };
  });

  /// [s] measured in full, with the native file's powers.
  Future<LoadedSourceLoudness> expectGolden(
    AudioSource s,
    String name,
  ) async {
    final result = await soloud.measureLoadedSourceLoudness(s);
    expect(result.outcome, LoadedSourceLoudnessOutcome.measured);
    expect(result.sampleRate, 44100);
    expect(result.channels, 2);
    expect(result.frameCount, 661500);
    expect(result.binFrames, 4410);
    expect(result.powers, hasLength(150));
    expect(
      result.frameCount / result.sampleRate,
      closeTo(soloud.getLength(s).inMicroseconds / 1e6, 0.01),
      reason: 'the bins cover the whole sound',
    );
    expect(result.powers.every((p) => p.isFinite && p >= 0), isTrue);
    for (final MapEntry(key: k, value: want) in _golden[name]!.entries) {
      expect(
        result.powers[k],
        closeTo(want, want * 1e-4),
        reason: '$name bin $k',
      );
    }
    return result;
  }

  for (final name in _golden.keys) {
    test('loadMem $name measures like the native decode', () async {
      final s = await soloud.loadMem(name, bytes[name]!);
      await expectGolden(s, name);
      await soloud.disposeSource(s);
    });

    test('loadUrl $name measures like the native decode', () async {
      final s = await soloud.loadUrl('$base/asset/$name');
      await expectGolden(s, name);
      await soloud.disposeSource(s);
    });
  }

  test('validity follows a reset, a refill and a dispose', () async {
    const name = 'sample-MP3.mp3';
    final s = await soloud.loadMem(name, bytes[name]!);
    final first = await expectGolden(s, name);
    expect(
      soloud.loadedSourceLoudnessValidity(s, first),
      LoadedSourceLoudnessValidity.current,
    );

    soloud.resetBufferStream(s);
    expect(
      soloud.loadedSourceLoudnessValidity(s, first),
      LoadedSourceLoudnessValidity.unsupported,
      reason: 'a reset stream is empty and unended',
    );
    expect(
      (await soloud.measureLoadedSourceLoudness(s)).outcome,
      LoadedSourceLoudnessOutcome.unsupported,
    );

    soloud
      ..addAudioDataStream(s, bytes[name]!)
      ..setDataIsEnded(s);
    expect(
      soloud.loadedSourceLoudnessValidity(s, first),
      LoadedSourceLoudnessValidity.changed,
      reason: 'the refill is a new generation',
    );
    final second = await expectGolden(s, name);
    expect(
      soloud.loadedSourceLoudnessValidity(s, second),
      LoadedSourceLoudnessValidity.current,
    );

    await soloud.disposeSource(s);
    expect(
      soloud.loadedSourceLoudnessValidity(s, second),
      LoadedSourceLoudnessValidity.changed,
    );
  });

  for (final name in [
    'sample-OPUS.opus',
    'sample-vorbis.ogg',
    'sample-WAV.wav',
    'sample-AAC.m4a',
  ]) {
    test('loadMem $name measures in full', () async {
      final s = await soloud.loadMem(name, bytes[name]!);
      final result = await soloud.measureLoadedSourceLoudness(s);
      expect(result.outcome, LoadedSourceLoudnessOutcome.measured);
      expect(result.frameCount, greaterThan(0));
      expect(
        result.powers,
        hasLength((result.frameCount + result.binFrames - 1) ~/
            result.binFrames),
      );
      expect(
        result.frameCount / result.sampleRate,
        closeTo(soloud.getLength(s).inMicroseconds / 1e6, 0.01),
      );
      expect(result.powers.every((p) => p.isFinite && p >= 0), isTrue);
      expect(result.powers.any((p) => p > 1e-6), isTrue, reason: 'not silent');
      await soloud.disposeSource(s);
    });
  }
}
