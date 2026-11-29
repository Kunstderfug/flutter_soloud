import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:test/test.dart';

import 'playback_anchor_binding_test_ffi.dart'
    if (dart.library.js_interop) 'playback_anchor_binding_test_web.dart';

void main() {
  test(
    'PlaybackAnchorState maps every native value through the public API',
    () {
      for (final state in PlaybackAnchorState.values) {
        expect(PlaybackAnchorState.fromValue(state.value), same(state));
      }
      // The native order, which src/enums.h and soloud.h share.
      expect(PlaybackAnchorState.values.map((s) => s.value), [
        0, 1, 2, 3, 4, 5, 6, 7, //
      ]);
    },
  );

  test('PlaybackAnchorState rejects an unknown native value', () {
    expect(
      () => PlaybackAnchorState.fromValue(PlaybackAnchorState.values.length),
      throwsArgumentError,
    );
  });

  test('only ok and delayed anchors are exact', () {
    expect(PlaybackAnchorState.values.where((s) => s.isExact), [
      PlaybackAnchorState.ok,
      PlaybackAnchorState.delayed,
    ]);
  });

  test('fromNative reads the nine values of one voice', () {
    final values = <double>[
      // Voice 0: not found, every value NaN.
      for (var i = 0; i < PlaybackAnchor.valueCount; i++) double.nan,
      // Voice 1: a looping voice on bus 0xfffff00a.
      1234.5, 10.25, 44100, 1, 44100, 100, 5000, 10.2, 4294963210,
    ];

    final missing = PlaybackAnchor.fromNative(4, values, 0);
    expect(missing.state, PlaybackAnchorState.notFound);
    expect(missing.frame, isNaN);
    expect(missing.busHandle, 0);
    expect(missing.loopStartFrame, isNull);
    expect(missing.loopEndFrame, isNull);

    final looping = PlaybackAnchor.fromNative(0, values, 9);
    expect(looping.state, PlaybackAnchorState.ok);
    expect(looping.frame, 1234.5);
    expect(looping.timeSeconds, 10.25);
    expect(looping.frameRate, 44100);
    expect(looping.lagFrames, 1);
    expect(looping.baseRate, 44100);
    expect(looping.loopStartFrame, 100);
    expect(looping.loopEndFrame, 5000);
    expect(looping.passTimeSeconds, 10.2);
    expect(looping.busHandle, 0xfffff00a);
  });

  test('fromNative reports a voice that does not loop without loop frames', () {
    final anchor = PlaybackAnchor.fromNative(2, const [
      7,
      double.nan,
      48000,
      2,
      48000,
      -1,
      -1,
      3.5,
      0,
    ], 0);
    expect(anchor.state, PlaybackAnchorState.paused);
    expect(anchor.timeSeconds, isNaN);
    expect(anchor.loopStartFrame, isNull);
    expect(anchor.loopEndFrame, isNull);
    expect(anchor.busHandle, 0);
  });

  registerPlaybackAnchorBindingTests();
}
