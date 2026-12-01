// ignore_for_file: avoid_print, document_ignores

// fork: Safari float-argument call guard. Fork-only file, imported by
// init_soloud.dart and compiled into init_soloud.js with it.
//
// In Safari, a Flutter app compiled with dart2wasm calls the module's wasm
// exports through strict-mode trampolines whose call into the export is a
// tail call. Seen with JavaScriptCore 22625.2.8.11.9 (Safari 27.2): f32/f64
// arguments then arrive at the export wrong (1.0 as 0, other values as
// unrelated numbers; integer arguments and float results are fine), so
// `setGlobalVolume(1)` sets 0 and the app is silent. JavaScriptCore's machine
// code suggests why: when optimized wasm code is further up the stack, the
// tail call leaves a stale register that the JS-to-wasm stub uses to unbox
// float arguments, so even a first call can be hit. The guard
// (`flutter_soloud_call_guard.js`, a classic script) wraps each wasm export
// that takes arguments so the final JS-to-wasm call is not a tail call. It
// must run before `self.Module_soloud` is published: the bindings pick up the
// module as soon as that global is set.

import 'dart:js_interop';

import 'package:web/web.dart' as web;

@JS('self.flutter_soloud_guard_wasm_calls')
external JSFunction? get _callGuardInstaller;

extension type _CallGuardMarker._(JSObject _) implements JSObject {
  external int get version;
  external int get wrapped;
  external int get skipped;
}

/// Loads `flutter_soloud_call_guard.js` if needed and applies it to [module],
/// the resolved module instance.
///
/// Throws when the script cannot be loaded or applied. The caller must not
/// publish the module then: initialization fails through
/// `self.flutter_soloud_ready` instead of running unguarded.
Future<void> installCallGuard(
  JSAny module,
  Future<void> Function(String src) loadScript,
  String assetsBase,
) async {
  final guardUrl = '${assetsBase}flutter_soloud_call_guard.js';
  if (_callGuardInstaller == null) {
    await loadScript(guardUrl);
  }
  final install = _callGuardInstaller;
  if (install == null) {
    throw StateError(
      'flutter_soloud: call guard not defined after loading $guardUrl',
    );
  }
  final marker =
      install.callAsFunction(null, module as JSObject) as _CallGuardMarker?;
  if (marker == null) {
    throw StateError('flutter_soloud: call guard returned no marker');
  }
  final msg =
      'flutter_soloud: call guard v${marker.version} installed '
      '(wrapped ${marker.wrapped}, skipped ${marker.skipped})';
  print(msg);
  web.console.log(msg.toJS);
}
