import 'package:flutter_soloud/src/bindings/bindings_player_web.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:test/test.dart';

void registerCaptureMonitorBindingTests() {
  test('web has no monitor state, and so no output device', () {
    final ret = FlutterSoLoudWeb().getCaptureMonitorState();

    expect(ret.error, PlayerErrors.notImplemented);
    expect(ret.result, isNull);
  });
}
