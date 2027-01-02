// SoLoud.getPlaybackAnchors and SoLoud.seekPrecise through the FFI exports,
// on the real engine. The anchor math itself is checked sample by sample in
// playback_anchor_test.cpp; this file checks the Dart API, the export layer
// and their argument checks.
@TestOn('vm')
@Tags(['device'])
library;

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

void main() {
  setUpEngineTests();

  /// Reads one anchor of [handle] once the engine reports it exact.
  Future<(PlaybackAnchors, PlaybackAnchor)> exactAnchor(
    SoundHandle handle,
  ) async {
    late PlaybackAnchors read;
    final exact = await waitUntil(() {
      read = SoLoud.instance.getPlaybackAnchors([handle]);
      return read.anchors.single.state == PlaybackAnchorState.ok;
    });
    expect(exact, isTrue, reason: '${read.anchors.single}');
    return (read, read.anchors.single);
  }

  test('an empty list returns no anchors and the engine time', () {
    final anchors = SoLoud.instance.getPlaybackAnchors(const []);
    expect(anchors.anchors, isEmpty);
    expect(anchors.engineTimeSeconds, isNonNegative);
  });

  test('more than 64 handles throw an ArgumentError', () {
    expect(
      () => SoLoud.instance.getPlaybackAnchors(
        List.filled(65, const SoundHandle(1)),
      ),
      throwsArgumentError,
    );
  });

  test('a playing voice reports an exact anchor in request order', () async {
    final sound = await loadSine(duration: const Duration(seconds: 5));
    final handle = SoLoud.instance.play(sound);
    final (_, anchor) = await exactAnchor(handle);

    expect(anchor.baseRate, 44100);
    expect(anchor.frameRate, closeTo(44100, 1e-6));
    expect(anchor.busHandle, 0);
    expect(anchor.loopStartFrame, isNull);
    expect(anchor.loopEndFrame, isNull);
    expect(anchor.timeSeconds.isFinite, isTrue);

    // An unknown handle is not found; the order of the request is kept.
    final both = SoLoud.instance.getPlaybackAnchors([
      const SoundHandle(0x7ffff123),
      handle,
    ]);
    expect(both.anchors.map((a) => a.state), [
      PlaybackAnchorState.notFound,
      PlaybackAnchorState.ok,
    ]);
  });

  test('two reads of a steady voice agree on the projected frame', () async {
    final sound = await loadSine(duration: const Duration(seconds: 5));
    final handle = SoLoud.instance.play(sound);
    final (_, first) = await exactAnchor(handle);
    await Future<void>.delayed(const Duration(milliseconds: 150));
    final (_, second) = await exactAnchor(handle);

    expect(second.timeSeconds, greaterThan(first.timeSeconds));
    final projected =
        first.frame +
        (second.timeSeconds - first.timeSeconds) * first.frameRate;
    expect(projected, closeTo(second.frame, 0.5));
  });

  test('a paused voice reports paused with no heard time', () async {
    final sound = await loadSine(duration: const Duration(seconds: 5));
    final handle = SoLoud.instance.play(sound, paused: true);
    final anchor = SoLoud.instance.getPlaybackAnchors([handle]).anchors.single;
    expect(anchor.state, PlaybackAnchorState.paused);
    expect(anchor.timeSeconds, isNaN);
    expect(anchor.frame, 0);
  });

  test(
    'seekFrame accepts exact frames and rejects negative positions',
    () async {
      final sound = await loadSine(duration: const Duration(seconds: 5));
      final handle = SoLoud.instance.play(sound, paused: true);
      SoLoud.instance.seekFrame(handle, 15053);
      expect(
        SoLoud.instance.getPlaybackAnchors([handle]).anchors.single.frame,
        15053,
      );
      expect(() => SoLoud.instance.seekFrame(handle, -1), throwsRangeError);
    },
  );

  test('seekPrecise lands on the requested source frame', () async {
    final sound = await loadSine(duration: const Duration(seconds: 5));
    final handle = SoLoud.instance.play(sound, paused: true);
    // A paused voice is not mixed, so the anchor shows the seek target.
    SoLoud.instance.seekPrecise(handle, 12345 / 44100);
    expect(
      SoLoud.instance.getPlaybackAnchors([handle]).anchors.single.frame,
      12345,
    );
    // A negative time seeks to the start.
    SoLoud.instance.seekPrecise(handle, -3);
    expect(
      SoLoud.instance.getPlaybackAnchors([handle]).anchors.single.frame,
      0,
    );
  });

  test(
    'seekPrecise rejects a non-finite time and an unseekable voice',
    () async {
      final sound = await loadSine();
      final handle = SoLoud.instance.play(sound, paused: true);
      expect(
        () => SoLoud.instance.seekPrecise(handle, double.nan),
        throwsArgumentError,
      );
      expect(
        () => SoLoud.instance.seekPrecise(handle, double.infinity),
        throwsArgumentError,
      );

      final synth = await loadTestWaveform();
      final synthHandle = SoLoud.instance.play(synth, paused: true);
      expect(
        () => SoLoud.instance.seekPrecise(synthHandle, 1),
        throwsA(isA<SoLoudInvalidParameterException>()),
      );
      expect(
        () => SoLoud.instance.seekPrecise(const SoundHandle(0x7ffff123), 1),
        throwsA(isA<SoLoudInvalidParameterException>()),
      );
    },
  );
}
