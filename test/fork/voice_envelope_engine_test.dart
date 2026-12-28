// SoLoud.setVoiceEnvelope and clearVoiceEnvelope through the FFI exports, on
// the real engine. The gain of every sample is checked in
// voice_envelope_test.cpp; this file checks that the Dart API hands over each
// value in its place, and its argument checks.
@TestOn('vm')
@Tags(['device'])
library;

import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/mixer_capture.dart';
import '../support/sounds.dart';

void main() {
  setUpEngineTests();
  final soloud = SoLoud.instance;

  // The level of loadTestSound, panned to the centre.
  final fullLevel = closeTo(0.05 * math.sqrt1_2, 1e-4);

  test('the output of a voice follows every part of its envelope', () async {
    final sound = await loadTestSound(
      signal: TestSignal.dc,
      duration: const Duration(seconds: 3),
    );
    // Keeps the device mixing before the sound starts.
    soloud.play(await loadSilence(), looping: true);

    Future<Float32List> record(VoiceEnvelope? envelope) async {
      final handle = soloud.play(sound, paused: true);
      if (envelope != null) {
        soloud.setVoiceEnvelope(handle, envelope);
      }
      final capture = OutputRecorder();
      await capture.more(4096);
      soloud.setPause(handle, false);
      await capture.more(24000);
      final out = await capture.finish();
      await soloud.stop(handle);
      return out;
    }

    // All parts overlap, and no two values are the same.
    const envelope = VoiceEnvelope(
      clipGain: 0.5,
      fadeInStartFrame: -1000,
      fadeInLengthFrames: 9000,
      fadeInCurve: VoiceFadeCurve.equalPower,
      fadeOutStartFrame: 4000,
      fadeOutLengthFrames: 11000,
      boundaryInLengthFrames: 3000,
      boundaryOutStartFrame: 7000,
      boundaryOutLengthFrames: 5000,
    );
    double gain(int n) {
      double t(int start, int length) => ((n - start) / length).clamp(0.0, 1.0);
      return 0.5 *
          math.sin(t(-1000, 9000) * math.pi / 2) *
          (1 - t(4000, 11000)) *
          t(0, 3000) *
          (1 - t(7000, 5000));
    }

    final plain = await record(null);
    final level = plain.reduce(math.max);
    expect(level, fullLevel);

    final out = await record(envelope);
    // The boundary ramp starts at zero: the first sound is frame 1 or 2. Find
    // the start that fits best, then every frame has to fit it.
    final first = out.indexWhere((s) => s != 0);
    expect(first, greaterThan(0));
    expect(out.length - first, greaterThan(12000));
    var best = double.infinity;
    for (var start = first - 3; start <= first; start++) {
      var worst = 0.0;
      for (var n = 3; n < 13000 && start + n < out.length; n++) {
        worst = math.max(worst, (out[start + n] - level * gain(n)).abs());
      }
      best = math.min(best, worst);
    }
    expect(best, lessThan(1e-6));
  });

  test('a cleared envelope and the next voice play at full gain', () async {
    final sound = await loadTestSound(
      signal: TestSignal.dc,
      duration: const Duration(seconds: 3),
    );
    soloud.play(await loadSilence(), looping: true);
    Future<double> peak() async {
      final capture = OutputRecorder();
      await capture.more(12000);
      return (await capture.finish()).reduce(math.max);
    }

    final handle = soloud.play(sound, paused: true);
    soloud
      ..setVoiceEnvelope(handle, const VoiceEnvelope(clipGain: 0))
      ..setPause(handle, false);
    expect(await peak(), 0);
    expect(soloud.getIsValidVoiceHandle(handle), isTrue);

    soloud.clearVoiceEnvelope(handle);
    final full = await peak();
    expect(full, fullLevel);
    // Nothing left to clear is not an error.
    soloud
      ..clearVoiceEnvelope(handle)
      ..setVoiceEnvelope(handle, const VoiceEnvelope(clipGain: 0));
    await soloud.stop(handle);

    soloud.play(sound);
    expect(await peak(), closeTo(full, 1e-6));
  });

  test('values out of range throw an ArgumentError', () async {
    final handle = soloud.play(await loadSine(), paused: true);
    for (final envelope in const [
      VoiceEnvelope(clipGain: double.nan),
      VoiceEnvelope(clipGain: double.infinity),
      VoiceEnvelope(clipGain: -0.1),
      VoiceEnvelope(fadeInLengthFrames: -1),
      VoiceEnvelope(fadeOutLengthFrames: -1),
      VoiceEnvelope(boundaryInLengthFrames: -1),
      VoiceEnvelope(boundaryOutLengthFrames: -1),
    ]) {
      expect(
        () => soloud.setVoiceEnvelope(handle, envelope),
        throwsArgumentError,
      );
    }
    // Finite as a double, but not as the engine's float.
    expect(
      () =>
          soloud.setVoiceEnvelope(handle, const VoiceEnvelope(clipGain: 1e300)),
      throwsA(isA<SoLoudInvalidParameterException>()),
    );
  });

  test('an unknown handle and a voice group throw', () async {
    const unknown = SoundHandle(0x7ffff123);
    expect(
      () => soloud.setVoiceEnvelope(unknown, const VoiceEnvelope()),
      throwsA(isA<SoLoudSoundHandleNotFoundCppException>()),
    );
    expect(
      () => soloud.clearVoiceEnvelope(unknown),
      throwsA(isA<SoLoudSoundHandleNotFoundCppException>()),
    );

    final handle = soloud.play(await loadSine(), paused: true);
    final group = soloud.createVoiceGroup();
    soloud.addVoicesToGroup(group, [handle]);
    expect(
      () => soloud.setVoiceEnvelope(group, const VoiceEnvelope()),
      throwsA(isA<SoLoudInvalidParameterException>()),
    );
    expect(
      () => soloud.clearVoiceEnvelope(group),
      throwsA(isA<SoLoudInvalidParameterException>()),
    );
  });
}
