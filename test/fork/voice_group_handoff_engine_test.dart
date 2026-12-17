// SoLoud.handoffVoiceGroups on the real engine. The output of the handoff is
// checked sample by sample in voice_group_handoff_test.cpp; this file checks
// the Dart API: what it commits, what it rejects and that a rejection changes
// nothing. It also runs in Chrome on the real WASM builds:
//   ./test/support/web_tests.sh [--wasm] \
//       test/fork/voice_group_handoff_engine_test.dart
@Tags(['device'])
library;

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';
import '../support/web_module/web_module.dart';

void main() {
  setUpAll(loadSoloudWebModule);
  setUpEngineTests();

  const fade = Duration(milliseconds: 20);
  final soloud = SoLoud.instance;

  /// Two playing voices and two prepared ones.
  Future<({List<SoundHandle> old, List<SoundHandle> next})> prepare() async {
    final sound = await loadSine(duration: const Duration(seconds: 20));
    return (
      old: [soloud.play(sound), soloud.play(sound, volume: 0)],
      next: [for (var i = 0; i < 2; i++) soloud.play(sound, paused: true)],
    );
  }

  /// Expects [call] to throw [matcher] and the voices to go on as they were.
  void expectRejected(
    ({List<SoundHandle> old, List<SoundHandle> next}) voices,
    void Function() call,
    Matcher matcher,
  ) {
    expect(call, throwsA(matcher));
    expect(voices.old.map(soloud.getPause), everyElement(isFalse));
    expect(voices.next.map(soloud.getPause), everyElement(isTrue));
  }

  test('pauses the old voices and starts the new ones', () async {
    final (:old, :next) = await prepare();
    for (final handle in next) {
      await soloud.seek(handle, const Duration(seconds: 5));
    }

    soloud.handoffVoiceGroups(outgoing: old, incoming: next, fade: fade);

    expect(next.map(soloud.getPause), everyElement(isFalse));
    expect(await waitUntil(() => old.every(soloud.getPause)), isTrue);
    expect(old.map(soloud.getIsValidVoiceHandle), everyElement(isTrue));
    expect(
      await waitUntil(
        () => next.every(
          (h) => soloud.getPosition(h) > const Duration(milliseconds: 5050),
        ),
      ),
      isTrue,
    );
    final stopped = old.map(soloud.getPosition).toList();
    await Future<void>.delayed(const Duration(milliseconds: 100));
    expect(old.map(soloud.getPosition), stopped);
  });

  test('can be handed back, and a zero fade switches at once', () async {
    final (:old, :next) = await prepare();
    soloud.handoffVoiceGroups(
      outgoing: old,
      incoming: next,
      fade: Duration.zero,
    );
    expect(old.map(soloud.getPause), everyElement(isTrue));
    expect(next.map(soloud.getPause), everyElement(isFalse));

    soloud.handoffVoiceGroups(
      outgoing: next,
      incoming: old,
      fade: Duration.zero,
    );
    expect(next.map(soloud.getPause), everyElement(isTrue));
    expect(old.map(soloud.getPause), everyElement(isFalse));
  });

  test('a paused old side counts and stays paused', () async {
    final (:old, :next) = await prepare();
    for (final handle in old) {
      soloud.setPause(handle, true);
    }
    soloud.handoffVoiceGroups(outgoing: old, incoming: next, fade: fade);
    expect(old.map(soloud.getPause), everyElement(isTrue));
    expect(next.map(soloud.getPause), everyElement(isFalse));
  });

  test('an ended old voice is ignored while another is left', () async {
    final (:old, :next) = await prepare();
    await soloud.stop(old.last);
    soloud.handoffVoiceGroups(
      outgoing: old,
      incoming: next,
      fade: Duration.zero,
    );
    expect(soloud.getPause(old.first), isTrue);
    expect(next.map(soloud.getPause), everyElement(isFalse));
  });

  test('bad lists and a negative fade throw an ArgumentError', () async {
    final voices = await prepare();
    final (:old, :next) = voices;
    final long = [for (var i = 0; i < 65; i++) SoundHandle(0x1001 + i)];
    void rejects(
      List<SoundHandle> outgoing,
      List<SoundHandle> incoming, [
      Duration fade = fade,
    ]) => expectRejected(
      voices,
      () => soloud.handoffVoiceGroups(
        outgoing: outgoing,
        incoming: incoming,
        fade: fade,
      ),
      isArgumentError,
    );

    rejects(const [], next);
    rejects(old, const []);
    rejects(long, next);
    rejects(old, long);
    rejects([old.first, old.first], next);
    rejects(old, [next.first, next.first]);
    rejects(old, [...next, old.last]);
    rejects(old, next, const Duration(microseconds: -1));
  });

  test('voices that cannot be handed over are rejected', () async {
    final voices = await prepare();
    final (:old, :next) = voices;
    final sound = await loadSine(duration: const Duration(seconds: 20));
    void rejects(
      List<SoundHandle> outgoing,
      List<SoundHandle> incoming,
      Matcher matcher,
    ) => expectRejected(
      voices,
      () => soloud.handoffVoiceGroups(
        outgoing: outgoing,
        incoming: incoming,
        fade: fade,
      ),
      matcher,
    );
    const notFound = TypeMatcher<SoLoudSoundHandleNotFoundCppException>();
    const invalid = TypeMatcher<SoLoudInvalidParameterException>();

    final ended = soloud.play(sound, paused: true);
    await soloud.stop(ended);
    rejects([ended], next, notFound);
    rejects(old, [...next, ended], notFound);

    final playing = soloud.play(sound);
    rejects(old, [...next, playing], invalid);

    final scheduled = soloud.play(sound, paused: true);
    soloud.scheduleStop(scheduled, const Duration(seconds: 10));
    rejects(old, [...next, scheduled], invalid);

    final group = soloud.createVoiceGroup();
    soloud.addVoicesToGroup(group, next);
    rejects(old, [group], invalid);
    rejects([group], next, invalid);
  });
}
