import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/bindings/js_extension.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_handle.dart';
import 'package:test/test.dart';

void registerPlaybackAnchorBindingTests() {
  test('web reports every anchor as unsupported with the engine time', () {
    jsEval('''
      globalThis.Module_soloud = globalThis.Module_soloud || {};
      globalThis.Module_soloud._getEngineTime = () => 12.5;
    ''');
    final bindings = FlutterSoLoudWeb();

    final ret = bindings.getPlaybackAnchors(const [
      SoundHandle(1),
      SoundHandle(2),
    ]);

    expect(ret.error, PlayerErrors.noError);
    expect(ret.result!.engineTimeSeconds, 12.5);
    expect(ret.result!.anchors.map((a) => a.state), [
      PlaybackAnchorState.unsupported,
      PlaybackAnchorState.unsupported,
    ]);
  });

  test('web seekPrecise calls seek and rejects a non-finite time', () {
    jsEval('''
      globalThis.Module_soloud = globalThis.Module_soloud || {};
      globalThis.Module_soloud._seek = (handle, time) => {
        globalThis.seekArgs = [handle, time];
        return 0;
      };
    ''');
    final bindings = FlutterSoLoudWeb();

    expect(
      bindings.seekPrecise(const SoundHandle(17), 300.25),
      PlayerErrors.noError,
    );
    jsEval('''
      if (globalThis.seekArgs[0] !== 17 || globalThis.seekArgs[1] !== 300.25) {
        throw new Error('unexpected seek arguments');
      }
    ''');
    expect(
      bindings.seekPrecise(const SoundHandle(17), double.nan),
      PlayerErrors.invalidParameter,
    );
  });

  test('web seekPrecise clamps a huge time to the largest float', () {
    jsEval('''
      globalThis.Module_soloud = globalThis.Module_soloud || {};
      globalThis.Module_soloud._seek = (handle, time) => {
        globalThis.seekArgs = [handle, time];
        return 0;
      };
    ''');
    final bindings = FlutterSoLoudWeb();

    expect(
      bindings.seekPrecise(const SoundHandle(17), 1e100),
      PlayerErrors.noError,
    );
    // The float argument of _seek: infinity would be rejected natively, so
    // a huge time arrives as the largest float (seek to the end).
    jsEval('''
      if (!Number.isFinite(Math.fround(globalThis.seekArgs[1]))) {
        throw new Error('seek time is not a finite float');
      }
      if (globalThis.seekArgs[1] !== 3.4028234663852886e38) {
        throw new Error('a huge seek time is not clamped to the largest float');
      }
    ''');
    expect(
      bindings.seekPrecise(const SoundHandle(17), -5),
      PlayerErrors.noError,
    );
    jsEval('''
      if (globalThis.seekArgs[1] !== 0) {
        throw new Error('a negative seek time is not clamped to 0');
      }
    ''');
  });

  test('web setLoopGap does nothing and reports no error', () {
    // No engine function is called: an empty module would throw.
    jsEval('globalThis.Module_soloud = {};');
    expect(
      FlutterSoLoudWeb().setLoopGap(
        const SoundHandle(17),
        const Duration(seconds: 2),
      ),
      PlayerErrors.noError,
    );
  });
}
