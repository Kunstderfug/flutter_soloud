import 'package:flutter_soloud/src/fork/peak_types.dart';

/// Web placeholder: Studio file peak jobs are native only.
class FlacPeakReader {
  /// Native-only; the web has no file peak jobs.
  FlacPeakReader(String path, int bucketsPerSecond) {
    throw UnsupportedError(
      'File peak jobs are native only: $path at $bucketsPerSecond buckets/s.',
    );
  }

  /// No native file peak ABI on web.
  static bool get isAvailable => false;

  /// Web cannot resolve native file peak symbols.
  static bool probeAvailability(void Function() resolve) => false;

  /// Native token, unavailable on the web.
  int get token => throw UnsupportedError('Native only.');

  /// Native-only incremental decode.
  NativePeakBatch step({bool copyPairs = true}) =>
      throw UnsupportedError('Native only.');

  /// Native-only cancellation.
  static void cancelToken(int token) {}

  /// Native-only release.
  void close() {}
}
