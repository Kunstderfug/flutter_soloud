// fork: the result of `SoLoud.measureLoadedSourceLoudness`, GPhil's
// loudness look-ahead over PCM the engine already keeps in memory. See
// FORK_MAINTENANCE.md.
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter_soloud/src/audio_source.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:logging/logging.dart';
import 'package:meta/meta.dart';

/// How a `SoLoud.measureLoadedSourceLoudness` call ended.
enum LoadedSourceLoudnessOutcome {
  /// Every bin of the source was measured; [LoadedSourceLoudness.powers]
  /// holds them.
  measured,

  /// The source keeps no complete float PCM in memory (a streamed file, an
  /// unfinished or released buffer stream, an unsupported format or rate),
  /// or the engine is not running.
  unsupported,

  /// The engine stayed busy (loading, starting or mixing under its locks)
  /// through every retry of one step. Nothing was measured; try again later.
  busy,

  /// The sound was disposed, reloaded, reset or changed length during the
  /// measurement, or the engine was restarted. What was measured is dropped.
  sourceChanged,

  /// The caller cancelled the measurement between two steps.
  cancelled,

  /// The measurement ran past its time limit (a very long sound, or a
  /// throttled browser tab). Nothing was measured; play with the live
  /// detector instead.
  timedOut,
}

/// Whether a sound still holds the PCM a [LoadedSourceLoudness] read, from
/// `SoLoud.loadedSourceLoudnessValidity`.
///
/// It applies to failed measurements too: a measurement that timed out or
/// was unsupported reports [current] while the sound is unchanged, so the
/// caller can tell that measuring again would read the same PCM.
enum LoadedSourceLoudnessValidity {
  /// The sound holds the same PCM as when the measurement started. The
  /// bins of a measured result describe it.
  current,

  /// The engine was busy and could not tell. Do not use the bins for now;
  /// ask again shortly.
  busy,

  /// The sound was disposed, reloaded, reset or changed, the engine
  /// restarted, or the measurement ended before it read the sound. The bins
  /// do not describe it; measuring again may.
  changed,

  /// The sound keeps no complete float PCM in memory now (a streamed file,
  /// an unfinished or released buffer stream). Measuring again will not
  /// help until it changes.
  unsupported,
}

/// The K-weighted loudness bins of a loaded sound, or why there are none.
///
/// Each power is the BS.1770 K-weighted signal power of one 100 ms bin,
/// summed over the channels (channel weights 1) and divided by the frames
/// the bin holds, so the last, shorter bin is not diluted. Non-finite
/// samples count as silence. The bins follow
/// [LoadedSourceLoudness.derivationVersion]; a cached envelope with another
/// version must be measured again.
@immutable
final class LoadedSourceLoudness {
  /// A measurement that produced no bins.
  LoadedSourceLoudness.failed(this.outcome, {this.steps = 0, this.source})
    : assert(
        outcome != LoadedSourceLoudnessOutcome.measured,
        'a failed measurement cannot be measured',
      ),
      sampleRate = 0,
      channels = 0,
      frameCount = 0,
      binFrames = 0,
      powers = Float64List(0),
      longestStep = Duration.zero;

  /// A complete measurement.
  @internal
  const LoadedSourceLoudness.measured({
    required this.sampleRate,
    required this.channels,
    required this.frameCount,
    required this.binFrames,
    required this.powers,
    required this.steps,
    required this.longestStep,
    required LoadedSourcePcmInfo this.source,
  }) : outcome = LoadedSourceLoudnessOutcome.measured;

  /// The version of the bin rules above. It changes whenever the same PCM
  /// would give different powers.
  static const int derivationVersion = 1;

  /// The most frames one native step covers.
  static const int maxStepFrames = 65536;

  /// The 100 ms bin of [sampleRate], at least one frame.
  static int binFramesFor(int sampleRate) {
    final frames = (sampleRate * 0.1).round();
    return frames < 1 ? 1 : frames;
  }

  /// How the measurement ended.
  final LoadedSourceLoudnessOutcome outcome;

  /// The source's sample rate, in Hz.
  final int sampleRate;

  /// The source's channel count, 1 or 2.
  final int channels;

  /// The source's length, in frames.
  final int frameCount;

  /// Frames per bin: [binFramesFor] of [sampleRate].
  final int binFrames;

  /// One power per bin, in source order; empty unless [outcome] is
  /// [LoadedSourceLoudnessOutcome.measured].
  final Float64List powers;

  /// Native steps run, including the one that ended a failed measurement.
  final int steps;

  /// The longest single native step, the longest the calling isolate was
  /// blocked at once.
  final Duration longestStep;

  /// What the engine first reported about the sound, to check later whether
  /// it still holds the same PCM; null when the measurement ended before it
  /// read the sound. Failed measurements keep it too.
  @internal
  final LoadedSourcePcmInfo? source;

  /// Whether [powers] holds the whole source.
  bool get isMeasured => outcome == LoadedSourceLoudnessOutcome.measured;
}

/// What the binding reports about a loaded sound's in-memory PCM.
@internal
typedef LoadedSourcePcmInfo = ({
  LoadedSourceLoudnessStatus status,
  int serialHi,
  int serialLo,
  int generationHi,
  int generationLo,
  int sampleRate,
  int channels,
  int frameCount,
});

/// One native measurement step: measures [frameCount] frames from
/// [startFrame] of the source [info] describes, carrying [filterState] and
/// writing one power per bin into [powers].
@internal
typedef LoadedSourceLoudnessStep =
    ({LoadedSourceLoudnessStatus status, int powersWritten}) Function(
      LoadedSourcePcmInfo info,
      int startFrame,
      int frameCount,
      int binFrames,
      Float64List filterState,
      Float64List powers,
    );

/// Whether a measurement of [source] may still use the engine: the engine
/// runs the session the measurement started in, [registered] (what
/// `SoLoud` holds under the source's hash) is still [source], and
/// `disposeSource` has not begun closing it. `disposeSource` disposes the
/// native sound before it removes the source from the registry, so the
/// closed event controller is what marks a disposal in progress.
@internal
bool loadedSourceIsLive({
  required bool engineInitialized,
  required bool sameEngineSession,
  required AudioSource? registered,
  required AudioSource source,
}) =>
    engineInitialized &&
    sameEngineSession &&
    identical(registered, source) &&
    !source.soundEventsController.isClosed;

final Logger _log = Logger('flutter_soloud.SoLoud.loadedSourceLoudness');

bool _sameSource(LoadedSourcePcmInfo a, LoadedSourcePcmInfo b) =>
    a.status == LoadedSourceLoudnessStatus.ok &&
    b.status == LoadedSourceLoudnessStatus.ok &&
    a.serialHi == b.serialHi &&
    a.serialLo == b.serialLo &&
    a.generationHi == b.generationHi &&
    a.generationLo == b.generationLo &&
    a.sampleRate == b.sampleRate &&
    a.channels == b.channels &&
    a.frameCount == b.frameCount;

/// Checks with one info read, without retrying, that [measurement] still
/// describes the sound: see [LoadedSourceLoudnessValidity].
@internal
LoadedSourceLoudnessValidity loadedSourceLoudnessValidity({
  required LoadedSourceLoudness measurement,
  required bool isLive,
  required LoadedSourcePcmInfo Function() readInfo,
}) {
  final measured = measurement.source;
  if (measured == null || !isLive) {
    return LoadedSourceLoudnessValidity.changed;
  }
  final now = readInfo();
  switch (now.status) {
    case LoadedSourceLoudnessStatus.busy:
      return LoadedSourceLoudnessValidity.busy;
    case LoadedSourceLoudnessStatus.unsupported:
      return LoadedSourceLoudnessValidity.unsupported;
    case LoadedSourceLoudnessStatus.invalidArgument:
    case LoadedSourceLoudnessStatus.sourceChanged:
      return LoadedSourceLoudnessValidity.changed;
    case LoadedSourceLoudnessStatus.ok:
      return _sameSource(now, measured)
          ? LoadedSourceLoudnessValidity.current
          : LoadedSourceLoudnessValidity.changed;
  }
}

/// Measures a loaded source step by step, yielding to the event loop
/// between steps.
///
/// [isLive] is checked before the first call and after every await; when it
/// fails the result is [LoadedSourceLoudnessOutcome.sourceChanged]. A busy
/// call is retried [busyRetries] times, [busyDelay] apart, and the whole
/// measurement retries at most [totalBusyRetries] times, before the result
/// is [LoadedSourceLoudnessOutcome.busy], so a busy engine can hold one
/// measurement back by at most [totalBusyRetries] × [busyDelay] in all.
/// After the last step the info is
/// read again and must match the info the measurement started with, so a
/// source that was reloaded, reset or changed length between two steps is
/// never reported as measured. [onStep] receives the duration of every
/// native measurement call.
///
/// The whole measurement, busy waits included, may take at most [timeLimit]
/// of wall time ([elapsedTime] reads it; by default a stopwatch started with
/// the call). Past it the result is [LoadedSourceLoudnessOutcome.timedOut],
/// checked with [isLive] after every await, so one measurement never holds
/// the caller's queue for long.
@internal
Future<LoadedSourceLoudness> runLoadedSourceLoudness({
  required LoadedSourcePcmInfo Function() readInfo,
  required LoadedSourceLoudnessStep measureStep,
  required bool Function() isLive,
  bool Function()? isCancelled,
  void Function(Duration elapsed)? onStep,
  Future<void> Function(Duration delay)? wait,
  int busyRetries = 8,
  int totalBusyRetries = 32,
  Duration busyDelay = const Duration(milliseconds: 2),
  Duration timeLimit = const Duration(seconds: 15),
  Duration Function()? elapsedTime,
}) async {
  final pause = wait ?? Future<void>.delayed;
  final wallClock = elapsedTime == null ? (Stopwatch()..start()) : null;
  final elapsedSoFar = elapsedTime ?? () => wallClock!.elapsed;
  var steps = 0;
  var busyLeft = totalBusyRetries;

  // What the engine first reported, once read; failures carry it so a
  // later validity check can tell whether the sound changed since.
  LoadedSourcePcmInfo? read;

  LoadedSourceLoudness failed(LoadedSourceLoudnessOutcome outcome) =>
      LoadedSourceLoudness.failed(outcome, steps: steps, source: read);

  // Null while the measurement may go on, else why it ended.
  LoadedSourceLoudnessOutcome? stopped() {
    if (!isLive()) {
      return LoadedSourceLoudnessOutcome.sourceChanged;
    }
    if (isCancelled?.call() ?? false) {
      return LoadedSourceLoudnessOutcome.cancelled;
    }
    if (elapsedSoFar() > timeLimit) {
      return LoadedSourceLoudnessOutcome.timedOut;
    }
    return null;
  }

  // Reads the info, retrying while the engine is busy. Null when it is
  // still busy after every retry or the measurement had to stop.
  Future<(LoadedSourcePcmInfo?, LoadedSourceLoudnessOutcome?)>
  infoWithRetries() async {
    for (var tries = 0; ; tries++) {
      final info = readInfo();
      if (info.status != LoadedSourceLoudnessStatus.busy) {
        return (info, null);
      }
      if (tries >= busyRetries || busyLeft <= 0) {
        return (null, LoadedSourceLoudnessOutcome.busy);
      }
      busyLeft--;
      await pause(busyDelay);
      final stop = stopped();
      if (stop != null) {
        return (null, stop);
      }
    }
  }

  final early = stopped();
  if (early != null) {
    return failed(early);
  }
  final (pinned, pinnedStop) = await infoWithRetries();
  if (pinned == null) {
    return failed(pinnedStop!);
  }
  read = pinned;
  // The await above yields even when the info was read at once.
  final afterInfo = stopped();
  if (afterInfo != null) {
    return failed(afterInfo);
  }
  switch (pinned.status) {
    case LoadedSourceLoudnessStatus.ok:
      break;
    case LoadedSourceLoudnessStatus.unsupported:
      return failed(LoadedSourceLoudnessOutcome.unsupported);
    // The engine no longer holds the hash: the sound was disposed.
    case LoadedSourceLoudnessStatus.invalidArgument:
    case LoadedSourceLoudnessStatus.sourceChanged:
    case LoadedSourceLoudnessStatus.busy:
      return failed(LoadedSourceLoudnessOutcome.sourceChanged);
  }
  if (pinned.sampleRate <= 0 ||
      pinned.channels < 1 ||
      pinned.channels > 2 ||
      pinned.frameCount <= 0) {
    return failed(LoadedSourceLoudnessOutcome.unsupported);
  }

  final binFrames = LoadedSourceLoudness.binFramesFor(pinned.sampleRate);
  final stepBins = LoadedSourceLoudness.maxStepFrames ~/ binFrames;
  final stepFrames = stepBins * binFrames;
  final powers = Float64List(
    (pinned.frameCount + binFrames - 1) ~/ binFrames,
  );
  final state = Float64List(loadedSourceLoudnessStateSize);
  final stepPowers = Float64List(stepBins);
  final clock = Stopwatch();
  var longest = Duration.zero;
  var start = 0;
  var bin = 0;

  while (start < pinned.frameCount) {
    final count = math.min(stepFrames, pinned.frameCount - start);
    var tries = 0;
    while (true) {
      clock
        ..reset()
        ..start();
      final result = measureStep(
        pinned,
        start,
        count,
        binFrames,
        state,
        stepPowers,
      );
      clock.stop();
      steps++;
      final elapsed = clock.elapsed;
      if (elapsed > longest) {
        longest = elapsed;
      }
      onStep?.call(elapsed);

      switch (result.status) {
        case LoadedSourceLoudnessStatus.ok:
          final expected = (count + binFrames - 1) ~/ binFrames;
          if (result.powersWritten != expected) {
            _log.warning(
              'measureLoadedSourceLoudness wrote ${result.powersWritten} '
              'bins, expected $expected',
            );
            return failed(LoadedSourceLoudnessOutcome.unsupported);
          }
          powers.setRange(bin, bin + expected, stepPowers);
          bin += expected;
        case LoadedSourceLoudnessStatus.busy:
          if (tries >= busyRetries || busyLeft <= 0) {
            return failed(LoadedSourceLoudnessOutcome.busy);
          }
          tries++;
          busyLeft--;
          await pause(busyDelay);
          final stop = stopped();
          if (stop != null) {
            return failed(stop);
          }
          continue;
        case LoadedSourceLoudnessStatus.sourceChanged:
          return failed(LoadedSourceLoudnessOutcome.sourceChanged);
        case LoadedSourceLoudnessStatus.unsupported:
          return failed(LoadedSourceLoudnessOutcome.unsupported);
        case LoadedSourceLoudnessStatus.invalidArgument:
          _log.warning(
            'measureLoadedSourceLoudness rejected step $start+$count '
            '(bin $binFrames) of ${pinned.frameCount} frames',
          );
          return failed(LoadedSourceLoudnessOutcome.unsupported);
      }
      break;
    }
    start += count;
    // Give the event loop a turn between steps.
    await pause(Duration.zero);
    final stop = stopped();
    if (stop != null) {
      return failed(stop);
    }
  }

  // Each step pins the source afresh, so check once more that the source the
  // bins came from is still the one the measurement started with.
  final (last, lastStop) = await infoWithRetries();
  if (last == null) {
    return failed(lastStop!);
  }
  final afterLast = stopped();
  if (afterLast != null) {
    return failed(afterLast);
  }
  if (!_sameSource(last, pinned)) {
    return failed(LoadedSourceLoudnessOutcome.sourceChanged);
  }

  return LoadedSourceLoudness.measured(
    sampleRate: pinned.sampleRate,
    channels: pinned.channels,
    frameCount: pinned.frameCount,
    binFrames: binFrames,
    powers: powers.asUnmodifiableView(),
    steps: steps,
    longestStep: longest,
    source: pinned,
  );
}
