// The fork's loaded-source loudness step loop (lib/src/fork/
// loaded_source_loudness.dart), against a fake engine: step layout, busy
// retries, the liveness guard around every await, cancellation and the
// final info check. The native steps themselves are tested by
// test/fork/loaded_source_loudness_test.cpp. See FORK_MAINTENANCE.md.
import 'dart:async';
import 'dart:typed_data';

import 'package:flutter_soloud/src/audio_source.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/fork/loaded_source_loudness.dart';
import 'package:flutter_soloud/src/sound_hash.dart';
import 'package:test/test.dart';

typedef _Info = LoadedSourcePcmInfo;
typedef _StepResult = ({LoadedSourceLoudnessStatus status, int powersWritten});

const _ok = LoadedSourceLoudnessStatus.ok;
const _busy = LoadedSourceLoudnessStatus.busy;
const _busyDelay = Duration(milliseconds: 2);

_Info _info({
  LoadedSourceLoudnessStatus status = _ok,
  int serialLo = 7,
  int generationLo = 0,
  int sampleRate = 48000,
  int channels = 2,
  int frameCount = 161760,
}) => (
  status: status,
  serialHi: 0,
  serialLo: serialLo,
  generationHi: 0,
  generationLo: generationLo,
  sampleRate: sampleRate,
  channels: channels,
  frameCount: frameCount,
);

/// A fake engine: each bin's power is its global index, and the filter
/// state counts the steps, so a lost or reordered step shows up.
class _FakeEngine {
  _FakeEngine({_Info? info}) : infos = [info ?? _info()];

  /// What the next readInfo calls return; the last entry repeats.
  final List<_Info> infos;
  int infoReads = 0;

  /// Statuses the next measure calls return before they measure.
  final List<LoadedSourceLoudnessStatus> stepStatuses = [];
  final calls = <({int start, int count, int bin})>[];
  final waits = <Duration>[];

  /// Called after each measure call, to change the world between steps.
  void Function(int call)? afterStep;

  _Info readInfo() {
    final index = infoReads < infos.length ? infoReads : infos.length - 1;
    infoReads++;
    return infos[index];
  }

  _StepResult measure(
    _Info info,
    int start,
    int count,
    int binFrames,
    Float64List state,
    Float64List powers,
  ) {
    calls.add((start: start, count: count, bin: binFrames));
    try {
      if (stepStatuses.isNotEmpty) {
        return (status: stepStatuses.removeAt(0), powersWritten: 0);
      }
      expect(state[0], start ~/ (binFrames * (65536 ~/ binFrames)));
      state[0] += 1;
      final bins = (count + binFrames - 1) ~/ binFrames;
      for (var i = 0; i < bins; i++) {
        powers[i] = (start ~/ binFrames + i).toDouble();
      }
      return (status: _ok, powersWritten: bins);
    } finally {
      afterStep?.call(calls.length);
    }
  }

  Future<LoadedSourceLoudness> run({
    bool Function()? isLive,
    bool Function()? isCancelled,
    void Function(Duration)? onStep,
  }) => runLoadedSourceLoudness(
    readInfo: readInfo,
    measureStep: measure,
    isLive: isLive ?? () => true,
    isCancelled: isCancelled,
    onStep: onStep,
    wait: (delay) async => waits.add(delay),
  );
}

void main() {
  test('bins are 100 ms, rounded half away from zero, at least one', () {
    expect(LoadedSourceLoudness.binFramesFor(48000), 4800);
    expect(LoadedSourceLoudness.binFramesFor(44100), 4410);
    expect(LoadedSourceLoudness.binFramesFor(11025), 1103);
    expect(LoadedSourceLoudness.binFramesFor(8000), 800);
    expect(LoadedSourceLoudness.binFramesFor(4), 1);
    expect(LoadedSourceLoudnessStatus.fromValue(3).name, 'sourceChanged');
    expect(
      () => LoadedSourceLoudnessStatus.fromValue(5),
      throwsArgumentError,
    );
  });

  test('measures whole-bin steps in order, the last one partial', () async {
    final engine = _FakeEngine();
    final steps = <Duration>[];

    final result = await engine.run(onStep: steps.add);

    expect(result.outcome, LoadedSourceLoudnessOutcome.measured);
    expect(result.isMeasured, isTrue);
    expect(result.sampleRate, 48000);
    expect(result.channels, 2);
    expect(result.frameCount, 161760);
    expect(result.binFrames, 4800);
    // 13 bins of 4800 frames per step: 62400, 62400, then 36960.
    expect(engine.calls, [
      (start: 0, count: 62400, bin: 4800),
      (start: 62400, count: 62400, bin: 4800),
      (start: 124800, count: 36960, bin: 4800),
    ]);
    expect(result.powers, [for (var i = 0; i < 34; i++) i.toDouble()]);
    expect(result.steps, 3);
    expect(steps, hasLength(3));
    // A turn for the event loop after every step, then the final info read.
    expect(engine.waits, List.filled(3, Duration.zero));
    expect(engine.infoReads, 2);
  });

  test('a busy step is retried, then gives up as busy', () async {
    final retried = _FakeEngine()..stepStatuses.addAll([_busy, _busy]);
    final measured = await retried.run();
    expect(measured.outcome, LoadedSourceLoudnessOutcome.measured);
    expect(measured.powers, hasLength(34));
    expect(retried.waits.take(2), List.filled(2, _busyDelay));

    final stuck = _FakeEngine()..stepStatuses.addAll(List.filled(9, _busy));
    final busy = await stuck.run();
    expect(busy.outcome, LoadedSourceLoudnessOutcome.busy);
    expect(busy.powers, isEmpty);
    expect(stuck.calls, hasLength(9));
  });

  test('busy retries across the whole measurement are capped', () async {
    // Seven busy calls before each step stay under the per-step limit, but
    // the fifth step would pass the total of 32.
    final engine = _FakeEngine(info: _info(frameCount: 62400 * 6));
    engine.stepStatuses.addAll(List.filled(7, _busy));
    engine.afterStep = (call) {
      // Call 8k is step k's ok call.
      if (call % 8 == 0) {
        engine.stepStatuses.addAll(List.filled(7, _busy));
      }
    };
    final result = await engine.run();
    expect(result.outcome, LoadedSourceLoudnessOutcome.busy);
    expect(engine.waits.where((d) => d == _busyDelay), hasLength(32));
    // Four whole steps of 7 busy calls and one ok call, then 4 + 1 more.
    expect(engine.calls, hasLength(4 * 8 + 5));
  });

  test('a busy info read is retried', () async {
    final engine = _FakeEngine()
      ..infos.insertAll(0, [_info(status: _busy), _info(status: _busy)]);
    final result = await engine.run();
    expect(result.outcome, LoadedSourceLoudnessOutcome.measured);

    final stuck = _FakeEngine(info: _info(status: _busy));
    expect(
      (await stuck.run()).outcome,
      LoadedSourceLoudnessOutcome.busy,
    );
    expect(stuck.infoReads, 9);
    expect(stuck.calls, isEmpty);
  });

  test('info statuses map to outcomes without measuring', () async {
    final cases = {
      LoadedSourceLoudnessStatus.unsupported:
          LoadedSourceLoudnessOutcome.unsupported,
      // The engine no longer holds the hash.
      LoadedSourceLoudnessStatus.invalidArgument:
          LoadedSourceLoudnessOutcome.sourceChanged,
    };
    for (final MapEntry(key: status, value: outcome) in cases.entries) {
      final engine = _FakeEngine(info: _info(status: status));
      expect((await engine.run()).outcome, outcome, reason: '$status');
      expect(engine.calls, isEmpty);
    }
    for (final info in [
      _info(frameCount: 0),
      _info(channels: 3),
      _info(sampleRate: 0),
    ]) {
      final engine = _FakeEngine(info: info);
      expect(
        (await engine.run()).outcome,
        LoadedSourceLoudnessOutcome.unsupported,
      );
      expect(engine.calls, isEmpty);
    }
  });

  test('step failures drop everything measured', () async {
    final cases = {
      LoadedSourceLoudnessStatus.sourceChanged:
          LoadedSourceLoudnessOutcome.sourceChanged,
      LoadedSourceLoudnessStatus.unsupported:
          LoadedSourceLoudnessOutcome.unsupported,
      LoadedSourceLoudnessStatus.invalidArgument:
          LoadedSourceLoudnessOutcome.unsupported,
    };
    for (final MapEntry(key: status, value: outcome) in cases.entries) {
      final engine = _FakeEngine();
      engine.afterStep = (call) {
        if (call == 1) {
          engine.stepStatuses.add(status);
        }
      };
      final result = await engine.run();
      expect(result.outcome, outcome, reason: '$status');
      expect(result.powers, isEmpty);
      expect(result.steps, 2);
    }
  });

  test('a step that writes the wrong bin count is rejected', () async {
    final result = await runLoadedSourceLoudness(
      readInfo: _info,
      measureStep: (info, start, count, bin, state, powers) =>
          (status: _ok, powersWritten: 12),
      isLive: () => true,
      wait: (_) async {},
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.unsupported);
  });

  test('nothing is read when the source is not live at the start', () async {
    final engine = _FakeEngine();
    final result = await engine.run(isLive: () => false);
    expect(result.outcome, LoadedSourceLoudnessOutcome.sourceChanged);
    expect(engine.infoReads, 0);
    expect(engine.calls, isEmpty);
  });

  test('a disposal in progress stops the measurement', () async {
    // disposeSource disposes the native sound, then closes the source's
    // event controller, and only then removes it from the registry.
    final source = AudioSource(const SoundHash(41));
    final registry = <SoundHash, AudioSource>{source.soundHash: source};
    final engine = _FakeEngine()
      ..afterStep = (call) {
        if (call == 1) {
          source.soundEventsController.close();
        }
      };

    final result = await engine.run(
      isLive: () => loadedSourceIsLive(
        engineInitialized: true,
        sameEngineSession: true,
        registered: registry[source.soundHash],
        source: source,
      ),
    );

    expect(registry[source.soundHash], same(source));
    expect(result.outcome, LoadedSourceLoudnessOutcome.sourceChanged);
    expect(result.powers, isEmpty);
    expect(engine.calls, hasLength(1));
  });

  test('an engine restart or reload between steps stops it', () async {
    final source = AudioSource(const SoundHash(42));
    final reloaded = AudioSource(const SoundHash(42));
    for (final change in ['session', 'registry', 'deinit']) {
      var session = 1;
      var initialized = true;
      final registry = <SoundHash, AudioSource>{source.soundHash: source};
      final engine = _FakeEngine()
        ..afterStep = (call) {
          if (call == 2) {
            switch (change) {
              case 'session':
                session++;
              case 'registry':
                registry[source.soundHash] = reloaded;
              case 'deinit':
                initialized = false;
            }
          }
        };

      final result = await engine.run(
        isLive: () => loadedSourceIsLive(
          engineInitialized: initialized,
          sameEngineSession: session == 1,
          registered: registry[source.soundHash],
          source: source,
        ),
      );

      expect(
        result.outcome,
        LoadedSourceLoudnessOutcome.sourceChanged,
        reason: change,
      );
      expect(engine.calls, hasLength(2), reason: change);
    }
  });

  test('the liveness guard checks each condition', () {
    final source = AudioSource(const SoundHash(43));
    bool live({
      bool initialized = true,
      bool sameSession = true,
      AudioSource? registered,
    }) => loadedSourceIsLive(
      engineInitialized: initialized,
      sameEngineSession: sameSession,
      registered: registered,
      source: source,
    );

    expect(live(registered: source), isTrue);
    expect(live(registered: source, initialized: false), isFalse);
    expect(live(registered: source, sameSession: false), isFalse);
    expect(live(), isFalse);
    expect(live(registered: AudioSource(const SoundHash(43))), isFalse);
    source.soundEventsController.close();
    expect(live(registered: source), isFalse);
  });

  test('cancelling between steps stops it', () async {
    final engine = _FakeEngine();
    final result = await engine.run(
      isCancelled: () => engine.calls.length >= 2,
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.cancelled);
    expect(result.powers, isEmpty);
    expect(engine.calls, hasLength(2));
  });

  test('a stop during the first info read is seen before measuring', () async {
    var live = true;
    final engine = _FakeEngine();
    final result = await runLoadedSourceLoudness(
      readInfo: () {
        // Runs before the code after the info await resumes.
        scheduleMicrotask(() => live = false);
        return engine.readInfo();
      },
      measureStep: engine.measure,
      isLive: () => live,
      wait: (_) async {},
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.sourceChanged);
    expect(engine.calls, isEmpty);
  });

  test('a cancel during the final info read drops the result', () async {
    var cancelled = false;
    final engine = _FakeEngine();
    final result = await runLoadedSourceLoudness(
      readInfo: () {
        if (engine.infoReads == 1) {
          scheduleMicrotask(() => cancelled = true);
        }
        return engine.readInfo();
      },
      measureStep: engine.measure,
      isLive: () => true,
      isCancelled: () => cancelled,
      wait: (_) async {},
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.cancelled);
    expect(result.powers, isEmpty);
    expect(engine.calls, hasLength(3));
  });

  test('a measurement past its time limit is dropped', () async {
    final engine = _FakeEngine(info: _info(frameCount: 62400 * 6));
    var now = Duration.zero;
    engine.afterStep = (_) => now += const Duration(seconds: 6);
    final result = await runLoadedSourceLoudness(
      readInfo: engine.readInfo,
      measureStep: engine.measure,
      isLive: () => true,
      wait: (_) async {},
      elapsedTime: () => now,
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.timedOut);
    expect(result.powers, isEmpty);
    // 18 s after the third step: the check after its await stops it.
    expect(engine.calls, hasLength(3));
  });

  test('busy waits count toward the time limit', () async {
    final engine = _FakeEngine()..stepStatuses.addAll([_busy, _busy]);
    var now = Duration.zero;
    final result = await runLoadedSourceLoudness(
      readInfo: engine.readInfo,
      measureStep: engine.measure,
      isLive: () => true,
      wait: (delay) async => now += const Duration(seconds: 8),
      elapsedTime: () => now,
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.timedOut);
    expect(engine.calls, hasLength(2));
  });

  test('a measurement that ends exactly at its limit is kept', () async {
    final engine = _FakeEngine();
    var now = Duration.zero;
    engine.afterStep = (_) => now += const Duration(seconds: 5);
    final result = await runLoadedSourceLoudness(
      readInfo: engine.readInfo,
      measureStep: engine.measure,
      isLive: () => true,
      wait: (_) async {},
      elapsedTime: () => now,
    );
    expect(result.outcome, LoadedSourceLoudnessOutcome.measured);
    expect(() => result.powers[0] = 1, throwsUnsupportedError);
  });

  test('a source that changed between steps is never measured', () async {
    final changes = <String, _Info>{
      'serial': _info(serialLo: 8),
      'generation': _info(generationLo: 1),
      'sample rate': _info(sampleRate: 44100),
      'channels': _info(channels: 1),
      'length': _info(frameCount: 161761),
      'status': _info(status: LoadedSourceLoudnessStatus.sourceChanged),
    };
    for (final MapEntry(key: what, value: last) in changes.entries) {
      final engine = _FakeEngine()..infos.add(last);
      final result = await engine.run();
      expect(
        result.outcome,
        LoadedSourceLoudnessOutcome.sourceChanged,
        reason: what,
      );
      expect(result.powers, isEmpty, reason: what);
      expect(engine.calls, hasLength(3), reason: what);
    }
  });

  group('validity', () {
    Future<LoadedSourceLoudness> measured() async {
      final result = await _FakeEngine().run();
      expect(result.isMeasured, isTrue);
      return result;
    }

    LoadedSourceLoudnessValidity check(
      LoadedSourceLoudness measurement,
      _Info now, {
      bool isLive = true,
      List<int>? reads,
    }) => loadedSourceLoudnessValidity(
      measurement: measurement,
      isLive: isLive,
      readInfo: () {
        reads?.add(1);
        return now;
      },
    );

    test('the same sound is current after one info read', () async {
      final reads = <int>[];
      expect(
        check(await measured(), _info(), reads: reads),
        LoadedSourceLoudnessValidity.current,
      );
      expect(reads, hasLength(1));
    });

    test('a busy engine is busy, never current', () async {
      expect(
        check(await measured(), _info(status: _busy)),
        LoadedSourceLoudnessValidity.busy,
      );
    });

    test('a sound that changed in any way is changed', () async {
      final measurement = await measured();
      final changes = <String, _Info>{
        'serial': _info(serialLo: 8),
        'generation': _info(generationLo: 1),
        'sample rate': _info(sampleRate: 44100),
        'channels': _info(channels: 1),
        'length': _info(frameCount: 161761),
        'source changed': _info(
          status: LoadedSourceLoudnessStatus.sourceChanged,
        ),
        'invalid argument': _info(
          status: LoadedSourceLoudnessStatus.invalidArgument,
        ),
      };
      for (final MapEntry(key: what, value: now) in changes.entries) {
        expect(
          check(measurement, now),
          LoadedSourceLoudnessValidity.changed,
          reason: what,
        );
      }
    });

    test('a sound that keeps no PCM any more is unsupported', () async {
      expect(
        check(
          await measured(),
          _info(status: LoadedSourceLoudnessStatus.unsupported),
        ),
        LoadedSourceLoudnessValidity.unsupported,
      );
    });

    test('a timed-out result is current until the sound changes', () async {
      final engine = _FakeEngine();
      var now = Duration.zero;
      engine.afterStep = (_) => now += const Duration(seconds: 16);
      final timedOut = await runLoadedSourceLoudness(
        readInfo: engine.readInfo,
        measureStep: engine.measure,
        isLive: () => true,
        wait: (_) async {},
        elapsedTime: () => now,
      );
      expect(timedOut.outcome, LoadedSourceLoudnessOutcome.timedOut);
      expect(timedOut.isMeasured, isFalse);
      expect(check(timedOut, _info()), LoadedSourceLoudnessValidity.current);
      expect(
        check(timedOut, _info(generationLo: 1)),
        LoadedSourceLoudnessValidity.changed,
        reason: 'reset or refilled in place',
      );
      expect(
        check(timedOut, _info(serialLo: 8)),
        LoadedSourceLoudnessValidity.changed,
        reason: 'reloaded',
      );
    });

    test('an unsupported sound stays unsupported until it changes', () async {
      final unsupported = _info(status: LoadedSourceLoudnessStatus.unsupported);
      final result = await _FakeEngine(info: unsupported).run();
      expect(result.outcome, LoadedSourceLoudnessOutcome.unsupported);
      expect(
        check(result, unsupported),
        LoadedSourceLoudnessValidity.unsupported,
      );
      expect(check(result, _info()), LoadedSourceLoudnessValidity.changed);
    });

    test('nothing is read before a measurement read the sound', () async {
      final reads = <int>[];
      expect(
        check(await measured(), _info(), isLive: false, reads: reads),
        LoadedSourceLoudnessValidity.changed,
      );
      final cancelled = await _FakeEngine().run(isCancelled: () => true);
      expect(cancelled.isMeasured, isFalse);
      expect(
        check(cancelled, _info(), reads: reads),
        LoadedSourceLoudnessValidity.changed,
      );
      expect(reads, isEmpty);
    });
  });
}
