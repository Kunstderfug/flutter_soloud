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
