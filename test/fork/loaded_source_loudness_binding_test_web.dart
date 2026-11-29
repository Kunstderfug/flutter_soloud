import 'dart:typed_data';

import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/bindings/js_extension.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_hash.dart';
import 'package:test/test.dart';

/// A fake module heap with `_malloc`, `_free`, `getValue` and `setValue`.
const _heap = '''
  globalThis.Module_soloud = globalThis.Module_soloud || {};
  (() => {
    const m = globalThis.Module_soloud;
    const view = new DataView(new ArrayBuffer(1 << 16));
    let next = 8;
    globalThis.lslHeap = view;
    globalThis.lslMallocs = 0;
    globalThis.lslFrees = [];
    m._malloc = (n) => {
      globalThis.lslMallocs++;
      const p = next;
      next += (n + 7) & ~7;
      return p;
    };
    m._free = (p) => { globalThis.lslFrees.push(p); };
    m.getValue = (p, type) => type === 'double'
        ? view.getFloat64(p, true) : view.getInt32(p, true);
    m.setValue = (p, v, type) => type === 'double'
        ? view.setFloat64(p, v, true) : view.setInt32(p, v, true);
  })();
''';

void registerLoadedSourceLoudnessBindingTests() {
  test('web binding reads the PCM info words unsigned', () {
    jsEval(_heap);
    jsEval('''
      globalThis.Module_soloud._getLoadedSourcePcmInfo =
          (hash, sHi, sLo, gHi, gLo, rate, channels, frames) => {
            const v = globalThis.lslHeap;
            globalThis.lslInfoHash = hash;
            v.setUint32(sHi, 1, true);
            v.setUint32(sLo, 0xfffffffe, true);
            v.setUint32(gHi, 0, true);
            v.setUint32(gLo, 3, true);
            v.setUint32(rate, 48000, true);
            v.setUint32(channels, 2, true);
            v.setUint32(frames, 0x80000001, true);
            return 0;
          };
    ''');

    final info = FlutterSoLoudWeb().getLoadedSourcePcmInfo(
      const SoundHash(0x7ffffff1),
    );

    expect(info.status, LoadedSourceLoudnessStatus.ok);
    expect(info.serialHi, 1);
    expect(info.serialLo, 0xfffffffe);
    expect(info.generationHi, 0);
    expect(info.generationLo, 3);
    expect(info.sampleRate, 48000);
    expect(info.channels, 2);
    expect(info.frameCount, 0x80000001);
    jsEval('''
      if (globalThis.lslInfoHash !== 0x7ffffff1 ||
          globalThis.lslFrees.length !== 1) {
        throw new Error('unexpected info call');
      }
    ''');
  });

  test('web binding carries state in and powers out', () {
    jsEval(_heap);
    jsEval('''
      globalThis.Module_soloud._measureLoadedSourceLoudness =
          (hash, sHi, sLo, gHi, gLo, start, count, bin, state, out, max,
           written) => {
            const v = globalThis.lslHeap;
            globalThis.lslMeasureArgs =
                [hash, sHi, sLo, gHi, gLo, start, count, bin, max];
            for (let i = 0; i < 8; i++) {
              v.setFloat64(state + i * 8,
                  v.getFloat64(state + i * 8, true) + 1, true);
            }
            v.setFloat64(out, 0.25, true);
            v.setFloat64(out + 8, 1e-300, true);
            v.setUint32(written, 2, true);
            return 0;
          };
    ''');
    final state = Float64List.fromList([0, 1, 2, 3, 4, 5, 6, 7.5]);
    final powers = Float64List(13);

    final result = FlutterSoLoudWeb().measureLoadedSourceLoudness(
      const SoundHash(9),
      serialHi: 0,
      serialLo: 0xfffffffe,
      generationHi: 0,
      generationLo: 2,
      startFrame: 62400,
      frameCount: 9600,
      binFrames: 4800,
      filterState: state,
      powers: powers,
    );

    expect(result.status, LoadedSourceLoudnessStatus.ok);
    expect(result.powersWritten, 2);
    expect(state, [1, 2, 3, 4, 5, 6, 7, 8.5]);
    expect(powers.take(3), [0.25, 1e-300, 0]);
    jsEval('''
      const a = globalThis.lslMeasureArgs;
      const want = [9, 0, 4294967294, 0, 2, 62400, 9600, 4800, 13];
      if (a.length !== want.length || a.some((x, i) => x !== want[i]) ||
          globalThis.lslFrees.length !== 1) {
        throw new Error('unexpected measure call: ' + a);
      }
    ''');
  });

  test('web binding refuses state of the wrong size without allocating', () {
    jsEval(_heap);
    final bindings = FlutterSoLoudWeb();
    for (final state in [Float64List(7), Float64List(9)]) {
      final result = bindings.measureLoadedSourceLoudness(
        const SoundHash(9),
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
    }
    jsEval('''
      if (globalThis.lslMallocs !== 0) {
        throw new Error('allocated for a refused call');
      }
    ''');
  });
}
