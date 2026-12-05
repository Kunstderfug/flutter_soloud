import 'dart:ffi' as ffi;
import 'dart:typed_data';

import 'package:ffi/ffi.dart';
import 'package:flutter_soloud/src/bindings/flutter_soloud_ffigen.dart'
    as native;
import 'package:flutter_soloud/src/fork/peak_types.dart';

void _check(native.PlayerErrors status) {
  if (status != native.PlayerErrors.noError) {
    throw NativePeakException(status.value);
  }
}

/// Incremental FLAC peaks without an engine or an audio device.
///
/// Create and step on a worker isolate. Always [close] in finally. The
/// transferable [token] lets another isolate call [cancelToken] while metadata
/// or PCM is being decoded. Close may also race a step safely: native shared
/// ownership keeps its resources alive until that step returns.
class FlacPeakReader {
  /// Creates a token without reading the file. Call [step] on a worker.
  FlacPeakReader(String path, int bucketsPerSecond) {
    if (path.contains('\u0000') ||
        bucketsPerSecond < 1 ||
        bucketsPerSecond > 1000) {
      throw ArgumentError('Invalid path or bucket rate.');
    }
    final filePath = path.toNativeUtf8();
    final out = calloc<ffi.Uint64>();
    try {
      _check(native.soloud_peakCreate(filePath.cast(), bucketsPerSecond, out));
      token = out.value;
    } finally {
      calloc.free(out);
      malloc.free(filePath);
    }
  }

  /// Transferable identity for [cancelToken]. Never a native pointer.
  late final int token;
  int _first = 0;
  bool _closed = false;

  /// Performs one bounded decode step and copies new completed buckets.
  ///
  /// [copyPairs] may be false between display updates to avoid copying tiny
  /// batches. A later call includes every pair since the last copy.
  /// A racing cancel may return the last completed batch; the following
  /// step reports cancellation. Completed buckets remain safe to copy.
  NativePeakBatch step({bool copyPairs = true}) {
    if (_closed) throw StateError('Peak reader is closed.');
    final info = calloc<native.SoloudPeakInfo>();
    try {
      _check(native.soloud_peakStep(token, info));
      final snapshot = info.ref;
      final first = _first;
      final count = snapshot.bucketCount - first;
      var pairs = Int16List(0);
      if ((copyPairs || snapshot.state == 1) &&
          count > 0 &&
          snapshot.state != 2) {
        final output = calloc<ffi.Int16>(count * 2);
        try {
          _check(native.soloud_peakCopy(token, first, count, output));
          pairs = Int16List.fromList(output.asTypedList(count * 2));
          _first += count;
        } finally {
          calloc.free(output);
        }
      }
      return NativePeakBatch(
        sampleRate: snapshot.sampleRate,
        channels: snapshot.channels,
        totalFrames: snapshot.totalFrames,
        completedFrames: snapshot.completedFrames,
        firstBucket: first,
        pairs: pairs,
        isComplete: snapshot.state == 1,
        isCancelled: snapshot.state == 2,
      );
    } finally {
      calloc.free(info);
    }
  }

  /// Requests cancellation from any isolate. Never waits for decoder I/O.
  static void cancelToken(int token) => _check(native.soloud_peakCancel(token));

  /// Releases this token. Idempotent; normally called by the worker in finally.
  void close() {
    if (_closed) return;
    _closed = true;
    _check(native.soloud_peakClose(token));
  }
}
