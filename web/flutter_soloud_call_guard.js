/*
 * flutter_soloud: Safari (JavaScriptCore) float-argument call guard.
 *
 * Problem: in Safari, a Flutter app compiled with dart2wasm calls each
 * `Module_soloud._xxx` export through a small strict-mode trampoline such as
 * `x0 => globalThis.Module_soloud._setGlobalVolume(x0)`, whose call into the
 * export is a proper tail call. Seen with JavaScriptCore 22625.2.8.11.9
 * (Safari 27.2): floating-point arguments (f32 and f64) then arrive at the
 * WebAssembly export wrong, 1.0 as 0 and other values as unrelated numbers,
 * while integer arguments and float results are intact. Making the final
 * JS-to-wasm call a normal call avoids it. JavaScriptCore's machine code
 * suggests why: when optimized wasm code is further up the stack, the tail
 * call leaves a stale register that the JS-to-wasm stub uses to unbox float
 * arguments, so even a first call can be hit. Chrome (V8), dart2js and
 * native builds are not affected.
 *
 * Fix: replace every wasm export that takes arguments with a small wrapper
 * whose call into the export is NOT in tail position. The result is stored
 * in a variable and returned on the next statement. Do not shorten the
 * wrapper to `return f.apply(...)`: that is a tail call again and brings
 * the bug back.
 *
 * Classic (non-module) script, shipped as-is: no compiler or minifier
 * rewrites it. init_soloud.js loads it and applies it to the module before
 * publishing `self.Module_soloud`.
 *
 * The multi-threaded build wraps its exports with Asyncify (JS functions
 * with a try/finally), so nothing matches here and the result is
 * {wrapped: 0}. That is a successful installation, not a failure.
 */
(function (root) {
  'use strict';

  var GUARD_VERSION = 1;
  var MARKER = '__flutterSoloudCallGuard';
  var NATIVE_CODE = /\[native code\]/;
  var fnToString = Function.prototype.toString;

  function guardExport(exported) {
    return function flutterSoloudGuardedWasmCall() {
      // Keep these two statements separate: the call must not be a tail call.
      var result = exported.apply(undefined, arguments);
      return result;
    };
  }

  /**
   * Wraps the module's wasm exports. Returns the marker
   * `{version, wrapped, skipped}`. Applying it again returns the same marker
   * without wrapping twice. Throws if [module] is not an object.
   */
  root.flutter_soloud_guard_wasm_calls = function (module) {
    if (module === null ||
        (typeof module !== 'object' && typeof module !== 'function')) {
      throw new TypeError('flutter_soloud call guard: module is not an object');
    }
    var existing = module[MARKER];
    if (existing && existing.version === GUARD_VERSION) {
      return existing;
    }
    var wrapped = 0;
    var skipped = 0;
    var names = Object.keys(module);
    for (var i = 0; i < names.length; i++) {
      var name = names[i];
      var exported = module[name];
      if (name.charAt(0) !== '_' || typeof exported !== 'function') {
        continue;
      }
      // Only real wasm exports with at least one parameter.
      // Function.length is the wasm parameter count.
      if (exported.length === 0 ||
          !NATIVE_CODE.test(fnToString.call(exported))) {
        skipped++;
        continue;
      }
      module[name] = guardExport(exported);
      wrapped++;
    }
    var marker = Object.freeze({
      version: GUARD_VERSION,
      wrapped: wrapped,
      skipped: skipped,
    });
    Object.defineProperty(module, MARKER, {
      value: marker,
      enumerable: false,
      configurable: false,
      writable: false,
    });
    return marker;
  };
})(typeof self !== 'undefined' ? self : globalThis);
