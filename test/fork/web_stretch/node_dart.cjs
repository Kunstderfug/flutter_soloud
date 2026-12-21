// Runs main.dart, compiled with `dart compile js` (main.js) or
// `dart compile wasm` (main.wasm, loaded through main.mjs), against a real
// web module. Usage: node node_dart.cjs <fork>/web <flavor> <main.js|main.wasm>
//
// Before main.dart runs, `Module_soloud` is absent, as while init_soloud.js
// is still loading. main.dart calls stretchTestStage to publish the
// MODULARIZE factory, a module missing an export, a module reporting
// another api version, and finally the real module.
'use strict';
const fs = require('fs');
const path = require('path');

const [webDir, flavor, compiled] = process.argv.slice(2);

(async () => {
  const factory = require(path.resolve(webDir, `${flavor}.js`));
  const real = await factory({
    wasmBinary: fs.readFileSync(path.resolve(webDir, `${flavor}.wasm`)),
  });
  // As init_soloud.js does before publishing the module: the Safari call
  // guard wraps the single-threaded build's exports (none in the other).
  require('vm').runInThisContext(
    fs.readFileSync(path.resolve(webDir, 'flutter_soloud_call_guard.js'), 'utf8'));
  const guard = globalThis.flutter_soloud_guard_wasm_calls(real);
  console.log(`call guard: ${guard.wrapped} exports wrapped`);

  const copyOf = (module) => {
    const copy = {};
    for (const key of Object.keys(module)) copy[key] = module[key];
    return copy;
  };
  const stages = {
    none: () => undefined,
    factory: () => function Module_soloud() {},
    missing: () => {
      const m = copyOf(real);
      delete m._gphil_stretch_append;
      return m;
    },
    version: () => Object.assign(copyOf(real), {
      _gphil_stretch_api_version: () => 1,
    }),
    real: () => real,
  };
  globalThis.self = globalThis;
  delete globalThis.Module_soloud;
  globalThis.stretchTestStage = (name) => {
    const module = stages[name]();
    if (module === undefined) delete globalThis.Module_soloud;
    else globalThis.Module_soloud = module;
  };

  const held = [];
  globalThis.stretchTestGrowHeap = () => {
    const before = (real.HEAPF32.length * 4);
    real.getValue(0, 'i32');
    while (held.length < 64) {
      const p = real._malloc(64 << 20);
      if (!p) throw new Error('could not grow the heap');
      held.push(p);
      real.getValue(0, 'i32');
      if ((real.HEAPF32.length * 4) > before) break;
    }
    return (real.HEAPF32.length * 4);
  };
  globalThis.stretchTestReleaseHeap = () => {
    for (const p of held.splice(0)) real._free(p);
  };

  // main.dart is synchronous; a failure surfaces as an uncaught exception.
  process.on('uncaughtException', (e) => {
    console.error(e && e.stack ? e.stack : e);
    console.log('RESULT dart stretch FAIL');
    process.exit(1);
  });
  if (compiled.endsWith('.wasm')) {
    // dart2wasm: main.mjs next to main.wasm loads it.
    const loader = path.resolve(compiled).replace(/\.wasm$/, '.mjs');
    const { compile } = await import(require('url').pathToFileURL(loader));
    const app = await compile(fs.readFileSync(path.resolve(compiled)));
    (await app.instantiate({})).invokeMain();
  } else {
    require(path.resolve(compiled));
  }
})().catch((e) => {
  console.error(e);
  console.log('RESULT dart stretch FAIL');
  process.exit(1);
});
