// fork: the native-build stand-in for lib/src/fork/fork_stretch_web.dart.
// Native builds stretch through the app's own bridges, so nothing here is ever
// available. See FORK_MAINTENANCE.md.
// ignore_for_file: public_member_api_docs, avoid_unused_constructor_parameters

import 'dart:typed_data';

final class ForkStretchException implements Exception {
  const ForkStretchException(this.message);
  final String message;
  @override
  String toString() => 'ForkStretchException: $message';
}

final class ForkStretchSource {
  ForkStretchSource(List<Float32List> channels)
      : frames = channels.isEmpty ? 0 : channels.first.length,
        channels = channels.length;
  final int frames;
  final int channels;
}

final class ForkStretch {
  ForkStretch._();

  static bool get isAvailable => false;

  static ForkStretch? create({
    required int channels,
    required double sampleRate,
  }) =>
      null;

  int get channels => throw UnsupportedError('web only');
  int get inputLatency => throw UnsupportedError('web only');
  int get outputLatency => throw UnsupportedError('web only');
  bool get isDisposed => true;

  int process({
    required ForkStretchSource source,
    required int sourceStart,
    required int sourceFrames,
    required int inputFrames,
    required int outputFrames,
    required double rate,
  }) =>
      throw UnsupportedError('web only');

  void seek({
    required ForkStretchSource source,
    required int sourceStart,
    required int frames,
    required double rate,
  }) =>
      throw UnsupportedError('web only');

  void reset() => throw UnsupportedError('web only');

  int flush({required int outputFrames, required double rate}) =>
      throw UnsupportedError('web only');

  void clearFlushed() => throw UnsupportedError('web only');

  void beginOutput(int frames) => throw UnsupportedError('web only');

  void appendProcessed({
    required int planarFrames,
    required int frames,
    required int destFrame,
  }) =>
      throw UnsupportedError('web only');

  void appendFlushed({
    required int fromFrame,
    required int frames,
    required int destFrame,
  }) =>
      throw UnsupportedError('web only');

  Float32List takeOutput(int frames) => throw UnsupportedError('web only');

  void dispose() {}
}
