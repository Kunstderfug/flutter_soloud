@TestOn('browser')
library;

import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/bindings/js_extension.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:flutter_soloud/src/sound_handle.dart';
import 'package:test/test.dart';

void main() {
  test('web binding passes each value in its place, frames as BigInt', () {
    jsEval('''
      const module = globalThis.Module_soloud = globalThis.Module_soloud || {};
      module._setVoiceEnvelope = (...args) => {
        globalThis.envelope = args;
        return 0;
      };
    ''');

    expect(
      FlutterSoLoudWeb().setVoiceEnvelope(
        const SoundHandle(17),
        const VoiceEnvelope(
          clipGain: 0.5,
          fadeInStartFrame: -5000000000,
          fadeInLengthFrames: 2,
          fadeInCurve: VoiceFadeCurve.equalPower,
          fadeOutStartFrame: 3,
          fadeOutLengthFrames: 4,
          boundaryInLengthFrames: 5,
          boundaryOutStartFrame: 6,
          boundaryOutLengthFrames: 7,
        ),
      ),
      PlayerErrors.noError,
    );
    jsEval('''
      const want = [17, 0.5, -5000000000n, 2n, 2, 3n, 4n, 1, 5n, 6n, 7n];
      const got = globalThis.envelope;
      if (got.length !== want.length || want.some((v, i) => v !== got[i])) {
        throw new Error('unexpected arguments: ' + got.join());
      }
    ''');
  });

  test('web binding handles runtime-negated zero and INT64_MIN', () {
    jsEval('''
      const module = globalThis.Module_soloud = globalThis.Module_soloud || {};
      module._setVoiceEnvelope = (...args) => {
        globalThis.envelope = args;
        return 0;
      };
    ''');

    final skipped = int.parse('0');
    final negZero = -skipped;
    // Exact -2^63 in IEEE-754 double (Dart2JS int) and 64-bit native int.
    const int64Min = -2147483648 * 4294967296;
    expect(
      FlutterSoLoudWeb().setVoiceEnvelope(
        const SoundHandle(19),
        VoiceEnvelope(
          fadeInStartFrame: negZero,
          fadeInLengthFrames: 100,
          fadeOutStartFrame: int64Min,
          fadeOutLengthFrames: 200,
          boundaryOutStartFrame: -5000000000,
        ),
      ),
      PlayerErrors.noError,
    );
    jsEval('''
      const want = [
        19, 1, 0n, 100n, 1, -9223372036854775808n, 200n, 1, 0n, -5000000000n, 0n,
      ];
      const got = globalThis.envelope;
      if (got.length !== want.length || want.some((v, i) => v !== got[i])) {
        throw new Error('unexpected arguments: ' + got.join());
      }
    ''');
  });

  test('web binding returns the errors of the engine', () {
    jsEval('''
      const module = globalThis.Module_soloud = globalThis.Module_soloud || {};
      module._setVoiceEnvelope = () => ${PlayerErrors.invalidParameter.value};
      module._clearVoiceEnvelope = (handle) =>
        handle === 17 ? 0 : ${PlayerErrors.soundHandleNotFound.value};
    ''');
    final web = FlutterSoLoudWeb();
    expect(
      web.setVoiceEnvelope(const SoundHandle(17), const VoiceEnvelope()),
      PlayerErrors.invalidParameter,
    );
    expect(web.clearVoiceEnvelope(const SoundHandle(17)), PlayerErrors.noError);
    expect(
      web.clearVoiceEnvelope(const SoundHandle(18)),
      PlayerErrors.soundHandleNotFound,
    );
  });
}
