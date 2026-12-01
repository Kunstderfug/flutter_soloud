// JavaScriptCore runner for main.dart (compiled with dart2wasm). Run by
// test/fork/run_web_call_guard_test.sh, which explains the check.
//
//   jsc -m jsc_float_calls.mjs -- raw <outDir>
//   jsc ../../../web/flutter_soloud_call_guard.js -m jsc_float_calls.mjs -- guard <outDir>
//
// Prints one line per signature and a final `RESULT` line.
const [mode, outDir] = globalThis.arguments;
if ((mode !== 'raw' && mode !== 'guard') || !outDir) {
  throw new Error('usage: jsc_float_calls.mjs -- raw|guard <outDir>');
}
const hasGuard = typeof globalThis.flutter_soloud_guard_wasm_calls === 'function';
if (hasGuard !== (mode === 'guard')) {
  throw new Error(`mode ${mode} but guard loaded: ${hasGuard}`);
}

function leb(n) { const o = []; do { let b = n & 0x7f; n >>>= 7; if (n) b |= 0x80; o.push(b); } while (n); return o; }
function str(s) { return [...leb(s.length), ...[...s].map((c) => c.charCodeAt(0))]; }
function sec(id, c) { return [id, ...leb(c.length), ...c]; }
function vec(items) { return [...leb(items.length), ...items.flat()]; }
function body(code) { const b = [0, ...code]; return [...leb(b.length), ...b]; }
const F32 = 0x7d, F64 = 0x7c, I32 = 0x7f;
const get = (i) => [0x20, i];
const f32 = (b) => [0x43, ...b];
const f64 = (b) => [0x44, ...b];
const ONE32 = [0, 0, 0x80, 0x3f], HALF32 = [0, 0, 0, 0x3f], ONEHALF32 = [0, 0, 0xc0, 0x3f];
const ONE64 = [0, 0, 0, 0, 0, 0, 0xf0, 0x3f], HALF64 = [0, 0, 0, 0, 0, 0, 0xe0, 0x3f];
const F32NE = 0x5c, F64NE = 0x62, I32NE = 0x47, OR = 0x72;
const i32is7 = (i) => [...get(i), 0x41, 7, I32NE];
// If the i32 on the stack is non-zero, bad += 1. Then return 0.
const countBad = [0x04, 0x40, 0x23, 0, 0x41, 1, 0x6a, 0x24, 0, 0x0b, 0x41, 0, 0x0b];
const play12 = [I32, I32, F32, F32, I32, I32, F64, F64, I32, I32, F32, I32];
const wasm = new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
  ...sec(1, vec([
    [0x60, 1, F32, 1, I32],
    [0x60, 1, F64, 1, I32],
    [0x60, 1, I32, 1, I32],
    [0x60, 2, I32, F32, 1, I32],
    [0x60, 12, ...play12, 1, I32],
    [0x60, 1, I32, 1, F32],
  ])),
  ...sec(3, vec([[0], [1], [2], [3], [4], [5]])),
  ...sec(6, vec([[I32, 1, 0x41, 0, 0x0b]])),
  ...sec(7, vec([
    [...str('s32'), 0, 0], [...str('s64'), 0, 1], [...str('sI'), 0, 2],
    [...str('s32b'), 0, 3], [...str('play12'), 0, 4], [...str('getF32'), 0, 5],
    [...str('bad'), 3, 0],
  ])),
  ...sec(10, vec([
    body([...get(0), ...f32(ONE32), F32NE, ...countBad]),
    body([...get(0), ...f64(ONE64), F64NE, ...countBad]),
    body([...get(0), 0x41, 1, I32NE, ...countBad]),
    body([...get(1), ...f32(ONE32), F32NE, ...i32is7(0), OR, ...countBad]),
    body([
      ...get(2), ...f32(ONE32), F32NE,
      ...get(3), ...f32(HALF32), F32NE, OR,
      ...get(6), ...f64(ONE64), F64NE, OR,
      ...get(7), ...f64(HALF64), F64NE, OR,
      ...get(10), ...f32(ONE32), F32NE, OR,
      ...i32is7(0), OR, ...i32is7(11), OR,
      ...countBad,
    ]),
    body([...f32(ONEHALF32), 0x0b]),
  ])),
]);
const inst = new WebAssembly.Instance(new WebAssembly.Module(wasm), {});
const e = inst.exports;
globalThis.Mod = {
  _set32: e.s32, _set64: e.s64, _setI: e.sI, _set32b: e.s32b,
  _play12: e.play12, _getF32: e.getF32, notAFunction: 1,
};
let marker = null;
if (hasGuard) {
  marker = globalThis.flutter_soloud_guard_wasm_calls(globalThis.Mod);
  const again = globalThis.flutter_soloud_guard_wasm_calls(globalThis.Mod);
  if (again !== marker || marker.wrapped !== 6 || marker.skipped !== 0) {
    throw new Error(`unexpected guard marker ${JSON.stringify(marker)}`);
  }
}
let prev = 0;
let totalBad = 0;
globalThis.report = (label, dartSideBad) => {
  const now = e.bad.value;
  const bad = now - prev + dartSideBad;
  prev = now;
  totalBad += bad;
  print(`[${mode}] ${label}: bad=${bad}/300000`);
};
const { compile } = await import(`${outDir}/main.mjs`);
const app = await compile(readFile(`${outDir}/main.wasm`, 'binary'));
(await app.instantiate({})).invokeMain();
print(`RESULT ${mode} totalBad=${totalBad} ${totalBad === 0 ? 'CLEAN' : 'CORRUPTED'}`);
