// The fork's loaded-source loudness measurement with the real engine: a
// float WAV loaded into memory gives the native golden bins, a streamed load
// and an unfinished buffer stream are unsupported, a finished preserved
// float stream is measured, and a disposal that begins mid-measurement
// drops the result. See FORK_MAINTENANCE.md.
@Tags(['device'])
library;

import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

/// The signal of the native golden test (dynamicSignal in
/// loaded_source_loudness_test.cpp): a rising tone with a loud passage and
/// a quiet tail, over a 50 Hz hum.
Float32List _dynamicSignal(int rate, int channels, int frames) {
  final out = Float32List(frames * channels);
  for (var f = 0; f < frames; f++) {
    final t = f / rate;
    var amp = 0.02 + 0.5 * t / 3.0;
    if (t > 1.2 && t < 1.7) {
      amp = 0.85;
    }
    if (t > 2.4) {
      amp = 0.004;
    }
    for (var c = 0; c < channels; c++) {
      final tone = math.sin(2 * math.pi * 997 * t + 0.3 * c);
      final hum = 0.25 * math.sin(2 * math.pi * 50 * t);
      out[f * channels + c] = amp * (tone + hum) * (c == 0 ? 1 : 0.6);
    }
  }
  return out;
}

Uint8List _floatWav(Float32List pcm, int channels, int rate) {
  final dataBytes = pcm.lengthInBytes;
  final header = ByteData(44);
  void tag(int at, String t) {
    for (var i = 0; i < 4; i++) {
      header.setUint8(at + i, t.codeUnitAt(i));
    }
  }

  tag(0, 'RIFF');
  header.setUint32(4, 36 + dataBytes, Endian.little);
  tag(8, 'WAVE');
  tag(12, 'fmt ');
  header
    ..setUint32(16, 16, Endian.little)
    ..setUint16(20, 3, Endian.little) // IEEE float
    ..setUint16(22, channels, Endian.little)
    ..setUint32(24, rate, Endian.little)
    ..setUint32(28, rate * channels * 4, Endian.little)
    ..setUint16(32, channels * 4, Endian.little)
    ..setUint16(34, 32, Endian.little);
  tag(36, 'data');
  header.setUint32(40, dataBytes, Endian.little);
  return Uint8List.fromList([
    ...header.buffer.asUint8List(),
    ...pcm.buffer.asUint8List(),
  ]);
}

/// Bins of the native golden test, 2 ch at 48 kHz, 34 bins.
const _golden = {
  0: 0.0006717869038727495,
  5: 0.010170979086013868,
  13: 0.5892485519433367,
  20: 0.1066799237191273,
  30: 1.3048513678276386e-05,
  33: 1.3077798811741579e-05,
};

const _frames = 48000 * 337 ~/ 100;

void _expectGolden(LoadedSourceLoudness result) {
  expect(result.outcome, LoadedSourceLoudnessOutcome.measured);
  expect(result.sampleRate, 48000);
  expect(result.channels, 2);
  expect(result.frameCount, _frames);
  expect(result.binFrames, 4800);
  expect(result.powers, hasLength(34));
  for (final MapEntry(key: bin, value: power) in _golden.entries) {
    expect(
      (result.powers[bin] - power).abs() / power,
      lessThan(1e-9),
      reason: 'bin $bin: ${result.powers[bin]} vs $power',
    );
  }
}

void main() {
  setUpEngineTests();

  test('a float WAV in memory gives the native golden bins', () async {
    final pcm = _dynamicSignal(48000, 2, _frames);
    final sound = await SoLoud.instance.loadMem(
      'lsl-golden.wav',
      _floatWav(pcm, 2, 48000),
    );
    final steps = <Duration>[];

    final result = await SoLoud.instance.measureLoadedSourceLoudness(
      sound,
      onStepMeasured: steps.add,
    );

    _expectGolden(result);
    expect(result.steps, 3);
    expect(steps, hasLength(3));
    expect(
      SoLoud.instance.loadedSourceLoudnessValidity(sound, result),
      LoadedSourceLoudnessValidity.current,
    );
    await SoLoud.instance.disposeSource(sound);
    expect(
      SoLoud.instance.loadedSourceLoudnessValidity(sound, result),
      LoadedSourceLoudnessValidity.changed,
      reason: 'disposed',
    );
  });

  test('a measurement of one sound does not validate another', () async {
    final bytes = _floatWav(_dynamicSignal(48000, 2, _frames), 2, 48000);
    final first = await SoLoud.instance.loadMem('lsl-first.wav', bytes);
    final second = await SoLoud.instance.loadMem('lsl-second.wav', bytes);
    final result = await SoLoud.instance.measureLoadedSourceLoudness(first);
    expect(result.isMeasured, isTrue);

    expect(
      SoLoud.instance.loadedSourceLoudnessValidity(second, result),
      LoadedSourceLoudnessValidity.changed,
    );
    await SoLoud.instance.disposeSource(first);
    await SoLoud.instance.disposeSource(second);
  });

  test('a finished preserved float stream is measured', () async {
    final pcm = _dynamicSignal(48000, 2, _frames);
    final stream = SoLoud.instance.setBufferStream(
      sampleRate: 48000,
      channels: Channels.stereo,
      format: BufferType.f32le,
      maxBufferSizeBytes: pcm.lengthInBytes + 4096,
    );
    SoLoud.instance.addAudioDataStream(stream, pcm.buffer.asUint8List());
    expect(
      (await SoLoud.instance.measureLoadedSourceLoudness(stream)).outcome,
      LoadedSourceLoudnessOutcome.unsupported,
      reason: 'not ended yet',
    );

    SoLoud.instance.setDataIsEnded(stream);
    final result = await SoLoud.instance.measureLoadedSourceLoudness(stream);
    _expectGolden(result);
    expect(
      SoLoud.instance.loadedSourceLoudnessValidity(stream, result),
      LoadedSourceLoudnessValidity.current,
    );
    await SoLoud.instance.disposeSource(stream);
  });

  test('a streamed file is unsupported', () async {
    final pcm = _dynamicSignal(48000, 2, 4800);
    final dir = Directory.systemTemp.createTempSync('lsl');
    addTearDown(() => dir.deleteSync(recursive: true));
    final file = File('${dir.path}/streamed.wav')
      ..writeAsBytesSync(_floatWav(pcm, 2, 48000));
    final sound = await SoLoud.instance.loadFile(
      file.path,
      mode: LoadMode.disk,
    );

    final result = await SoLoud.instance.measureLoadedSourceLoudness(sound);

    expect(result.outcome, LoadedSourceLoudnessOutcome.unsupported);
    expect(result.powers, isEmpty);
    await SoLoud.instance.disposeSource(sound);
  });

  test('a disposal that begins mid-measurement drops the result', () async {
    final pcm = _dynamicSignal(48000, 2, _frames);
    final sound = await SoLoud.instance.loadMem(
      'lsl-dispose.wav',
      _floatWav(pcm, 2, 48000),
    );
    Future<void>? disposing;

    final result = await SoLoud.instance.measureLoadedSourceLoudness(
      sound,
      onStepMeasured: (_) =>
          disposing ??= SoLoud.instance.disposeSource(sound),
    );

    expect(result.outcome, LoadedSourceLoudnessOutcome.sourceChanged);
    expect(result.powers, isEmpty);
    expect(result.steps, 1);
    await disposing;
  });

  test('cancelling and engine shutdown end it without throwing', () async {
    final pcm = _dynamicSignal(48000, 2, _frames);
    final sound = await SoLoud.instance.loadMem(
      'lsl-cancel.wav',
      _floatWav(pcm, 2, 48000),
    );
    var steps = 0;
    final measured = await SoLoud.instance.measureLoadedSourceLoudness(sound);
    expect(measured.isMeasured, isTrue);
    final cancelled = await SoLoud.instance.measureLoadedSourceLoudness(
      sound,
      isCancelled: () => steps >= 1,
      onStepMeasured: (_) => steps++,
    );
    expect(cancelled.outcome, LoadedSourceLoudnessOutcome.cancelled);

    final shutDown = await SoLoud.instance.measureLoadedSourceLoudness(
      sound,
      onStepMeasured: (_) => SoLoud.instance.deinit(),
    );
    expect(shutDown.outcome, LoadedSourceLoudnessOutcome.sourceChanged);
    expect(
      SoLoud.instance.loadedSourceLoudnessValidity(sound, measured),
      LoadedSourceLoudnessValidity.changed,
      reason: 'after deinit',
    );
    expect(
      (await SoLoud.instance.measureLoadedSourceLoudness(sound)).outcome,
      LoadedSourceLoudnessOutcome.unsupported,
    );
  });
}
