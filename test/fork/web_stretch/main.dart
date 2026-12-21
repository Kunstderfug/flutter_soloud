// ForkStretch (lib/fork_stretch.dart) compiled to JavaScript and run in node
// against the real web modules by node_dart.cjs; see run_web_stretch_test.sh.
//
// 1. Readiness: isAvailable is false with no module, with the MODULARIZE
//    factory, with an export missing and with another api version, and none
//    of those answers is kept once the real module is published.
// 2. A seek, process, append, flush cycle through the Dart API: the output
//    is finite, clamped and not silent.
// 3. Argument checks: frame counts, source and output ranges, a
//    planarFrames mismatch, out-of-range create arguments.
// 4. Heap growth: takeOutput is the same before and after the heap grows.
// 5. The 32-stretch limit throws ForkStretchException; dispose is
//    idempotent and later calls throw StateError.
import 'dart:js_interop';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter_soloud/fork_stretch.dart';

/// Sets `Module_soloud` for a readiness stage (node_dart.cjs).
@JS('stretchTestStage')
external void _stage(String name);

/// Grows the WASM heap by at least 64 MiB and returns the new size in bytes.
@JS('stretchTestGrowHeap')
external int _growHeap();

/// Frees what [_growHeap] took.
@JS('stretchTestReleaseHeap')
external void _releaseHeap();

var _checks = 0;

void _expect(bool ok, String what) {
  _checks++;
  if (!ok) {
    throw StateError('FAILED: $what');
  }
}

void _throws<T extends Object>(void Function() body, String what) {
  try {
    body();
  } on T {
    _checks++;
    return;
  }
  throw StateError('FAILED: $what did not throw $T');
}

void _readiness() {
  for (final stage in ['none', 'factory', 'missing', 'version']) {
    _stage(stage);
    _expect(!ForkStretch.isAvailable, 'isAvailable false for "$stage"');
    _expect(
      ForkStretch.create(channels: 2, sampleRate: 48000) == null,
      'create null for "$stage"',
    );
  }
  _stage('real');
  _expect(ForkStretch.isAvailable, 'isAvailable after the late load');
  // A factory again (a reloaded page segment) must not keep the true.
  _stage('factory');
  _expect(!ForkStretch.isAvailable, 'isAvailable false for a new factory');
  _stage('missing');
  _expect(!ForkStretch.isAvailable, 'isAvailable false, missing export');
  _stage('real');
  _expect(ForkStretch.isAvailable, 'isAvailable back on the real module');
}

ForkStretchSource _tone(int frames) => ForkStretchSource([
      for (var c = 0; c < 2; c++)
        Float32List.fromList([
          for (var i = 0; i < frames; i++)
            0.6 * math.sin(2 * math.pi * (220 + 110 * c) * i / 48000),
        ]),
    ]);

void _checkBlock(Float32List out, int frames, String what) {
  _expect(out.length == frames * 2, '$what length');
  for (final s in out) {
    if (!s.isFinite || s < -1 || s > 1) {
      throw StateError('FAILED: $what sample $s');
    }
  }
}

double _rms(Float32List out) {
  var sum = 0.0;
  for (final s in out) {
    sum += s * s;
  }
  return out.isEmpty ? 0 : math.sqrt(sum / out.length);
}

Map<String, Object> _cycle() {
  _expect(
    ForkStretch.create(channels: 0, sampleRate: 48000) == null &&
        ForkStretch.create(channels: 9, sampleRate: 48000) == null &&
        ForkStretch.create(channels: 2, sampleRate: 1000) == null &&
        ForkStretch.create(channels: 2, sampleRate: double.nan) == null,
    'create null outside the limits',
  );
  final source = _tone(48000 * 2);
  final stretch = ForkStretch.create(channels: 2, sampleRate: 48000)!;
  _expect(stretch.inputLatency > 0 && stretch.outputLatency > 0, 'latency');
  const rate = 0.8;
  const inFrames = 1024;
  const outFrames = 1280;
  stretch.seek(
    source: source,
    sourceStart: 0,
    frames: stretch.inputLatency,
    rate: rate,
  );
  var read = stretch.inputLatency;
  var rms = 0.0;
  for (var block = 0; block < 12; block++) {
    final produced = stretch.process(
      source: source,
      sourceStart: read,
      sourceFrames: inFrames,
      inputFrames: inFrames,
      outputFrames: outFrames,
      rate: rate,
    );
    _expect(produced == outFrames, 'process produced');
    read += inFrames;
    stretch
      ..beginOutput(outFrames)
      ..appendProcessed(
        planarFrames: outFrames,
        frames: outFrames,
        destFrame: 0,
      );
    final out = stretch.takeOutput(outFrames);
    _checkBlock(out, outFrames, 'block $block');
    rms = _rms(out);
  }
  _expect(rms > 0.1, 'output is not silent ($rms)');

  // The source runs out: silence after the last frames.
  stretch.process(
    source: source,
    sourceStart: source.frames - 100,
    sourceFrames: 100,
    inputFrames: inFrames,
    outputFrames: outFrames,
    rate: rate,
  );

  // Argument checks.
  _throws<RangeError>(
    () => stretch.process(
      source: source,
      sourceStart: 0,
      sourceFrames: 10,
      inputFrames: (1 << 20) + 1,
      outputFrames: 10,
      rate: rate,
    ),
    'inputFrames past the limit',
  );
  _throws<RangeError>(
    () => stretch.process(
      source: source,
      sourceStart: source.frames - 10,
      sourceFrames: 20,
      inputFrames: 20,
      outputFrames: 20,
      rate: rate,
    ),
    'source range past the end',
  );
  _throws<RangeError>(
    () => stretch.process(
      source: source,
      sourceStart: 0,
      sourceFrames: 30,
      inputFrames: 20,
      outputFrames: 20,
      rate: rate,
    ),
    'sourceFrames longer than inputFrames',
  );
  _throws<ArgumentError>(
    () => stretch.process(
      source: ForkStretchSource([Float32List(100)]),
      sourceStart: 0,
      sourceFrames: 10,
      inputFrames: 10,
      outputFrames: 10,
      rate: rate,
    ),
    'a source with the wrong channel count',
  );
  stretch.beginOutput(outFrames);
  _throws<ArgumentError>(
    () => stretch.appendProcessed(
      planarFrames: outFrames - 1,
      frames: 10,
      destFrame: 0,
    ),
    'planarFrames mismatch',
  );
  _throws<RangeError>(
    () => stretch.appendProcessed(
      planarFrames: outFrames,
      frames: outFrames,
      destFrame: 1,
    ),
    'append past the output',
  );
  _throws<RangeError>(
    () => stretch.appendProcessed(
      planarFrames: outFrames,
      frames: 0x7fffffff,
      destFrame: 0x7fffffff,
    ),
    'append range that overflows int32',
  );
  _throws<RangeError>(
    () => stretch.takeOutput(outFrames + 1),
    'takeOutput past the output',
  );

  // Flush.
  final tail = stretch.outputLatency;
  final flushed = stretch.flush(outputFrames: tail, rate: rate);
  _expect(flushed == tail, 'flush produced');
  stretch
    ..beginOutput(tail)
    ..appendFlushed(fromFrame: 0, frames: tail, destFrame: 0);
  _throws<RangeError>(
    () => stretch.appendFlushed(fromFrame: 1, frames: tail, destFrame: 0),
    'flush range past the store',
  );
  final flushOut = stretch.takeOutput(tail);
  _checkBlock(flushOut, tail, 'flush');
  stretch
    ..clearFlushed()
    ..appendFlushed(fromFrame: 0, frames: tail, destFrame: 0)
    ..beginOutput(outFrames)
    ..appendProcessed(
      planarFrames: outFrames,
      frames: outFrames,
      destFrame: 0,
    );

  // Heap growth: the copy taken after a growth matches the one before.
  final before = stretch.takeOutput(outFrames);
  final grownTo = _growHeap();
  final after = stretch.takeOutput(outFrames);
  _releaseHeap();
  var same = before.length == after.length;
  for (var i = 0; same && i < before.length; i++) {
    same = before[i] == after[i];
  }
  _expect(same, 'takeOutput unchanged across a heap growth');
  _expect(
    after.buffer.lengthInBytes == after.lengthInBytes,
    'takeOutput holds exactly its samples, not the heap',
  );

  stretch
    ..reset()
    ..dispose()
    ..dispose();
  _expect(stretch.isDisposed, 'isDisposed');
  _throws<StateError>(
    () => stretch.beginOutput(10),
    'a call after dispose',
  );
  _throws<StateError>(stretch.reset, 'reset after dispose');
  return {'rms': (rms * 1000).round() / 1000, 'heapGrewToMiB': grownTo >> 20};
}

void _limit() {
  final alive = <ForkStretch>[];
  try {
    for (var i = 0; i < 32; i++) {
      alive.add(ForkStretch.create(channels: 1, sampleRate: 8000)!);
    }
    _throws<ForkStretchException>(
      () => ForkStretch.create(channels: 1, sampleRate: 8000),
      'the 33rd stretch',
    );
  } finally {
    for (final s in alive) {
      s.dispose();
    }
  }
  final again = ForkStretch.create(channels: 1, sampleRate: 8000);
  _expect(again != null, 'create after the limit is freed');
  again!.dispose();
}

@JS('console.log')
external void _log(String message);

void main() {
  _readiness();
  final cycle = _cycle();
  _limit();
  _log('dart stretch: $_checks checks, $cycle');
  _log('RESULT dart stretch PASS');
}
