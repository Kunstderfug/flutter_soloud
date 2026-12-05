import 'dart:typed_data';

/// Failure from the file-only native peak reader.
class NativePeakException implements Exception {
  /// Creates a failure with a native PlayerErrors value.
  const NativePeakException(this.code);

  /// Native PlayerErrors value: 1 waveform limits (no legacy retry),
  /// 2 missing, 3 damaged, 7 unavailable, 29 unsupported channel layout.
  final int code;

  @override
  String toString() => 'NativePeakException($code)';
}

/// An immutable snapshot of completed source-frame buckets.
class NativePeakBatch {
  /// Creates a batch. [pairs] belongs exclusively to the receiver.
  const NativePeakBatch({
    required this.sampleRate,
    required this.channels,
    required this.totalFrames,
    required this.completedFrames,
    required this.firstBucket,
    required this.pairs,
    required this.isComplete,
    required this.isCancelled,
  });

  /// Original source sample rate, zero until STREAMINFO has arrived.
  final int sampleRate;

  /// Original channel count (one or two), zero until known.
  final int channels;

  /// Declared source length, zero until known.
  final int totalFrames;

  /// Frames decoded so far, including an unfinished bucket.
  final int completedFrames;

  /// Index of the first min/max pair in this batch.
  final int firstBucket;

  /// Signed 16-bit min/max pairs, using extrema across channels.
  final Int16List pairs;

  /// Every frame was read and the file's integrity checks passed.
  final bool isComplete;

  /// The token was cancelled; no more steps should be requested.
  final bool isCancelled;
}
