// SoLoud.setLoopGap through the FFI export, on the real engine. The exact
// frames are checked in loop_gap_test.cpp; this file checks the Dart API, the
// export layer, groups and stale handles.
@TestOn('vm')
@Tags(['device'])
library;

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

void main() {
  setUpEngineTests();

  const loopStart = Duration(milliseconds: 100);
  const loopEnd = Duration(milliseconds: 300);

  Future<SoundHandle> playLoop() async => SoLoud.instance.play(
    await loadSine(duration: const Duration(seconds: 5)),
    paused: true,
    looping: true,
    loopingStartAt: loopStart,
    loopingEndAt: loopEnd,
  );

  Future<bool> inGap(SoundHandle handle) => waitUntil(
    () =>
        SoLoud.instance.getPosition(handle) >
        loopEnd + const Duration(milliseconds: 100),
  );

  test('the position runs past the loop end, then the loop starts', () async {
    final handle = await playLoop();
    SoLoud.instance
      ..setLoopGap(handle, const Duration(milliseconds: 600))
      ..setPause(handle, false);

    expect(await inGap(handle), isTrue);
    expect(
      SoLoud.instance.getPlaybackAnchors([handle]).anchors.single.state,
      PlaybackAnchorState.inexact,
    );
    expect(
      await waitUntil(() => SoLoud.instance.getPosition(handle) < loopEnd),
      isTrue,
    );
    expect(SoLoud.instance.getIsValidVoiceHandle(handle), isTrue);
  });

  test('pause holds the gap and a seek leaves it', () async {
    final handle = await playLoop();
    SoLoud.instance
      ..setLoopGap(handle, const Duration(seconds: 5))
      ..setPause(handle, false);
    expect(await inGap(handle), isTrue);

    SoLoud.instance.setPause(handle, true);
    final held = SoLoud.instance.getPosition(handle);
    await Future<void>.delayed(const Duration(milliseconds: 100));
    expect(SoLoud.instance.getPosition(handle), held);

    await SoLoud.instance.seek(handle, const Duration(milliseconds: 200));
    expect(
      SoLoud.instance.getPosition(handle),
      const Duration(milliseconds: 200),
    );
    expect(
      SoLoud.instance.getPlaybackAnchors([handle]).anchors.single.frame,
      8820,
    );
  });

  test('a group call reaches every voice and zero ends the gap', () async {
    final handles = [await playLoop(), await playLoop()];
    final group = SoLoud.instance.createVoiceGroup();
    SoLoud.instance
      ..addVoicesToGroup(group, handles)
      // Longer than the limit: clamped to 5 s.
      ..setLoopGap(group, const Duration(hours: 1))
      ..setPause(group, false);
    for (final handle in handles) {
      expect(await inGap(handle), isTrue);
    }

    // A negative gap is zero, which ends the running one at once.
    SoLoud.instance.setLoopGap(group, const Duration(seconds: -1));
    for (final handle in handles) {
      expect(
        await waitUntil(() => SoLoud.instance.getPosition(handle) < loopEnd),
        isTrue,
      );
    }
  });

  test('a handle that is no longer valid is ignored', () async {
    final handle = await playLoop();
    await SoLoud.instance.stop(handle);
    SoLoud.instance
      ..setLoopGap(handle, const Duration(seconds: 1))
      ..setLoopGap(const SoundHandle(0x7ffff123), const Duration(seconds: 1));
  });
}
