import 'dart:typed_data';

import 'package:flutter_soloud/src/bindings/bindings_player_ffi.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_hash.dart';
import 'package:test/test.dart';

void registerLoadedSourceLoudnessBindingTests() {
  test('FFI binding refuses filter state of the wrong size', () {
    final bindings = FlutterSoLoudFfi();
    for (final state in [Float64List(7), Float64List(9), Float64List(0)]) {
      final result = bindings.measureLoadedSourceLoudness(
        const SoundHash(1),
        serialHi: 0,
        serialLo: 1,
        generationHi: 0,
        generationLo: 0,
        startFrame: 0,
        frameCount: 4800,
        binFrames: 4800,
        filterState: state,
        powers: Float64List(1),
      );
      expect(result.status, LoadedSourceLoudnessStatus.invalidArgument);
      expect(result.powersWritten, 0);
    }
    final empty = bindings.measureLoadedSourceLoudness(
      const SoundHash(1),
      serialHi: 0,
      serialLo: 1,
      generationHi: 0,
      generationLo: 0,
      startFrame: 0,
      frameCount: 4800,
      binFrames: 4800,
      filterState: Float64List(loadedSourceLoudnessStateSize),
      powers: Float64List(0),
    );
    expect(empty.status, LoadedSourceLoudnessStatus.invalidArgument);
  });
}
