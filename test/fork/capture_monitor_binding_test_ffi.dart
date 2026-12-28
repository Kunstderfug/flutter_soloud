import 'package:flutter_soloud/src/bindings/bindings_player_ffi.dart';
import 'package:flutter_soloud/src/enums.dart';
import 'package:test/test.dart';

void registerCaptureMonitorBindingTests() {
  test('without an output the monitor state names no device', () {
    final ret = FlutterSoLoudFfi().getCaptureMonitorState();

    expect(ret.error, PlayerErrors.noError);
    expect(ret.result!.routeGeneration, greaterThan(0));
    expect(ret.result!.enabled, isFalse);
    expect(ret.result!.outputDeviceId, 0);
  });
}
