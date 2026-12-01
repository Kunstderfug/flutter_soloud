// dart2wasm program for the Safari float-argument check. Run by
// test/fork/run_web_call_guard_test.sh, which explains the check.
//
// Each external below compiles to a strict-mode dart2wasm trampoline such as
// `x0 => globalThis.Mod._set32(x0)`, the same shape the plugin uses for
// `Module_soloud._xxx`. `Mod` holds exports of a small wasm module (built in
// jsc_float_calls.mjs) that counts every call whose float arguments are not
// the expected values.
import 'dart:js_interop';

@JS('Mod._set32')
external int _set32(double v);

@JS('Mod._set64')
external int _set64(double v);

@JS('Mod._setI')
external int _setI(int v);

@JS('Mod._set32b')
external int _set32b(int handle, double v);

// Same parameter shape as the plugin's `_play` export.
@JS('Mod._play12')
external int _play12(
  int a,
  int b,
  double volume,
  double pan,
  int c,
  int d,
  double e,
  double f,
  int g,
  int h,
  double i,
  int j,
);

@JS('Mod._getF32')
external double _getF32(int handle);

@JS('report')
external void _report(JSString label, int dartSideBad);

/// Calls per signature. Corruption shows up once the calling wasm code is
/// optimized, so a long loop is needed to see it here.
const int calls = 300000;

class _Holder {
  double volume = 1;
  double half = 0.5;
}

void main() {
  final h = _Holder();
  for (var i = 0; i < calls; i++) {
    _set32(h.volume);
  }
  _report('f32 param'.toJS, 0);
  for (var i = 0; i < calls; i++) {
    _set64(h.volume);
  }
  _report('f64 param'.toJS, 0);
  for (var i = 0; i < calls; i++) {
    _setI(1);
  }
  _report('i32 param'.toJS, 0);
  for (var i = 0; i < calls; i++) {
    _set32b(7, h.volume);
  }
  _report('(i32,f32) params'.toJS, 0);
  for (var i = 0; i < calls; i++) {
    _play12(7, 7, h.volume, h.half, 7, 7, h.volume, h.half, 7, 7, h.volume, 7);
  }
  _report('play-shaped 12 params'.toJS, 0);
  var badReturns = 0;
  for (var i = 0; i < calls; i++) {
    if (_getF32(7) != 1.5) {
      badReturns++;
    }
  }
  _report('f32 return'.toJS, badReturns);
}
