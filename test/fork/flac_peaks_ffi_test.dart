@TestOn('vm')
library;

import 'dart:ffi' as ffi;
import 'dart:io';
import 'dart:isolate';

import 'package:ffi/ffi.dart';
import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_soloud/src/bindings/flutter_soloud_ffigen.dart'
    as native;
import 'package:test/test.dart';

String _fixture(String name) => 'test/fork/fixtures/peaks/$name.flac';

({NativePeakBatch last, List<int> pairs}) _read(String name) {
  final reader = FlacPeakReader(_fixture(name), 100);
  final pairs = <int>[];
  try {
    while (true) {
      final batch = reader.step();
      expect(batch.firstBucket, pairs.length ~/ 2);
      pairs.addAll(batch.pairs);
      if (batch.isComplete) {
        return (last: batch, pairs: pairs);
      }
    }
  } finally {
    reader
      ..close()
      ..close();
  }
}

void main() {
  test('missing native symbols are unavailable rather than corrupt', () {
    expect(FlacPeakReader.isAvailable, isTrue);
    expect(
      FlacPeakReader.probeAvailability(
        () => ffi.DynamicLibrary.process()
            .lookup<ffi.NativeFunction<ffi.Void Function()>>(
              'soloud_peak_missing_abi_regression_test',
            ),
      ),
      isFalse,
    );
    expect(
      FlacPeakReader.probeAvailability(() => throw StateError('missing asset')),
      isFalse,
    );
  });

  test('FFI reads mono 8-bit and 24-bit with the same scaling', () {
    final eight = _read('pcm8');
    final twentyFour = _read('pcm24');
    expect(eight.pairs, twentyFour.pairs);
    expect(eight.last.channels, 1);
    expect(eight.last.totalFrames, 132301);
  });

  test('unknown length resolves at EOF; metadata-only FLAC is empty', () {
    final unknown = _read('unknown-length');
    expect(unknown.pairs, _read('pcm24').pairs);
    expect(unknown.last.totalFrames, 132301);
    final empty = _read('empty');
    expect(empty.pairs, isEmpty);
    expect(empty.last.totalFrames, 0);
    expect(empty.last.channels, 1);
  });

  test('valid surround audio is unsupported rather than corrupt', () {
    expect(
      () => _read('surround'),
      throwsA(
        isA<NativePeakException>().having((error) => error.code, 'code', 29),
      ),
    );
  });

  test('cancel between native step and copy preserves completed buckets', () {
    final reader = FlacPeakReader(_fixture('pcm24'), 100);
    final info = calloc<native.SoloudPeakInfo>();
    try {
      expect(
        native.soloud_peakStep(reader.token, info),
        native.PlayerErrors.noError,
      );
      expect(info.ref.bucketCount, greaterThan(0));
      FlacPeakReader.cancelToken(reader.token);
      final pairs = calloc<ffi.Int16>(info.ref.bucketCount * 2);
      try {
        expect(
          native.soloud_peakCopy(reader.token, 0, info.ref.bucketCount, pairs),
          native.PlayerErrors.noError,
        );
        expect(pairs.value, lessThan(0));
      } finally {
        calloc.free(pairs);
      }
      expect(reader.step().isCancelled, isTrue);
    } finally {
      calloc.free(info);
      reader.close();
    }
  });

  test(
    'FlacPeakReader step and copy tolerate cross-isolate cancellation',
    () async {
      for (var iteration = 0; iteration < 30; iteration++) {
        final reader = FlacPeakReader(_fixture('pcm24'), 100);
        try {
          reader.step(copyPairs: false);
          final token = reader.token;
          final cancelling = Isolate.run(
            () => FlacPeakReader.cancelToken(token),
          );
          // The other isolate can cancel during either native call in step().
          final batch = reader.step();
          expect(batch.firstBucket, 0);
          await cancelling;
          expect(reader.step().isCancelled, isTrue);
        } finally {
          reader.close();
        }
      }
    },
  );

  test('close releases the source file for folder move and deletion', () async {
    final root = await Directory.systemTemp.createTemp('peak_close_');
    final source = await File(
      _fixture('pcm24'),
    ).copy('${root.path}/audio.flac');
    final reader = FlacPeakReader(source.path, 100);
    try {
      reader.step();
    } finally {
      reader.close();
    }
    final moved = await root.rename('${root.path}-moved');
    await moved.delete(recursive: true);
  });

  test(
    'a file removed between create and step reports missing source',
    () async {
      final root = await Directory.systemTemp.createTemp('peak_missing_');
      final source = await File(
        _fixture('pcm24'),
      ).copy('${root.path}/audio.flac');
      final reader = FlacPeakReader(source.path, 100);
      try {
        await source.delete();
        expect(
          reader.step,
          throwsA(
            isA<NativePeakException>().having((error) => error.code, 'code', 2),
          ),
        );
      } finally {
        reader.close();
        await root.delete(recursive: true);
      }
    },
  );
}
