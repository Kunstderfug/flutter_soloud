// Node checks for web/flutter_soloud_call_guard.js and web/init_soloud.js.
// Run by test/fork/run_web_call_guard_test.sh. Usage: node node_contract.cjs <fork>/web
//
// 1. Guard contract on the real single-threaded glue: which exports are
//    wrapped, idempotence, marker, argument/return/exception pass-through.
// 2. Guard contract on an Asyncify-style module (multi-threaded build shape):
//    nothing wrapped, still a valid installation.
// 3. The compiled init_soloud.js with a minimal fake DOM: the module is
//    guarded before `self.Module_soloud` is published, and a missing guard
//    script rejects `flutter_soloud_ready` without publishing the module.
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert');

const webDir = path.resolve(process.argv[2] || path.join(__dirname, '../../../web'));
const guardSource = fs.readFileSync(path.join(webDir, 'flutter_soloud_call_guard.js'), 'utf8');
const initSource = fs.readFileSync(path.join(webDir, 'init_soloud.js'), 'utf8');
const stGlue = path.join(webDir, 'libflutter_soloud_plugin.js');

function loadGuard() {
  const ctx = { Object, Function, TypeError };
  ctx.self = ctx;
  vm.runInNewContext(guardSource, ctx);
  return ctx.flutter_soloud_guard_wasm_calls;
}

async function guardOnRealGlue() {
  const guard = loadGuard();
  const factory = require(stGlue);
  const m = await factory({ locateFile: (p) => path.join(webDir, p) });
  const fns = Object.keys(m).filter((k) => k[0] === '_' && typeof m[k] === 'function');
  const isNative = (f) => /\[native code\]/.test(Function.prototype.toString.call(f));
  const expected = fns.filter((k) => isNative(m[k]) && m[k].length > 0);
  const before = Object.fromEntries(fns.map((k) => [k, m[k]]));

  const marker = guard(m);
  assert.strictEqual(marker.version, 1);
  assert.strictEqual(marker.wrapped, expected.length);
  assert.strictEqual(marker.skipped, fns.length - expected.length);
  assert.ok(Object.isFrozen(marker));
  assert.ok(!Object.keys(m).includes('__flutterSoloudCallGuard'), 'marker must not be enumerable');
  for (const k of fns) {
    assert.strictEqual(m[k] !== before[k], expected.includes(k), `wrap state of ${k}`);
  }
  assert.strictEqual(guard(m), marker, 'second install returns the same marker');
  for (const k of expected) {
    assert.ok(!isNative(m[k]), `${k} still native after second install`);
  }
  // Pass-through: return values, arguments, exceptions.
  const ptr = m._malloc(64);
  assert.ok(typeof ptr === 'number' && ptr > 0, 'malloc returns a pointer');
  m._free(ptr);
  for (const name of ['_setGlobalVolume', '_setVolume', '_play', '_seek', '_setRelativePlaySpeed']) {
    assert.ok(expected.includes(name), `${name} is wrapped`);
  }
  assert.ok(!expected.includes('_getGlobalVolume'), 'zero-argument getters stay native');
  let threw = null;
  try {
    m._free(0x7fffffff);
  } catch (e) {
    threw = e;
  }
  assert.ok(threw instanceof WebAssembly.RuntimeError, 'wasm traps propagate');
  assert.throws(() => guard(null), TypeError);
  return { functions: fns.length, wrapped: marker.wrapped, skipped: marker.skipped };
}

function guardOnAsyncifyShape() {
  const guard = loadGuard();
  const native = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
    0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, 1, 6, 1, 0x60, 1, 0x7d, 1, 0x7f,
    3, 2, 1, 0, 7, 5, 1, 1, 0x66, 0, 0, 10, 6, 1, 4, 0, 0x41, 0, 0x0b,
  ])), {}).exports.f;
  // emscripten Asyncify.instrumentFunction shape.
  const wrapper = (...args) => {
    try {
      return native(...args);
    } finally {
      /* bookkeeping */
    }
  };
  const m = { _setGlobalVolume: wrapper };
  const marker = guard(m);
  assert.strictEqual(marker.wrapped, 0);
  assert.strictEqual(marker.skipped, 1);
  assert.strictEqual(m._setGlobalVolume, wrapper);
  return { wrapped: marker.wrapped, skipped: marker.skipped };
}

// Runs the compiled init_soloud.js against a fake page. [guardAvailable]
// decides whether loading flutter_soloud_call_guard.js succeeds.
function runInit(guardAvailable) {
  const loaded = [];
  const published = [];
  const logs = [];
  let factory = null;
  const ctx = {
    console: { log: (m) => logs.push(String(m)), error: (m) => logs.push(`ERROR ${m}`) },
    setTimeout, clearTimeout, queueMicrotask,
    crossOriginIsolated: false,
  };
  ctx.self = ctx;
  ctx.globalThis = ctx;
  ctx.window = ctx;
  ctx.document = {
    head: {
      appendChild(script) {
        const src = script.src;
        loaded.push(src);
        setTimeout(() => {
          if (src.endsWith('libflutter_soloud_plugin.js')) {
            factory = require(stGlue);
            ctx.Module_soloud = (cfg) => factory(Object.assign(cfg, {
              locateFile: (p) => path.join(webDir, p),
            }));
            script.onload({});
          } else if (src.endsWith('flutter_soloud_call_guard.js') && guardAvailable) {
            vm.runInContext(guardSource, ctx);
            script.onload({});
          } else {
            script.onerror({});
          }
        }, 0);
        return script;
      },
    },
    currentScript: null,
    createElement: () => ({}),
  };
  ctx.HTMLScriptElement = function () { return {}; };
  vm.createContext(ctx);
  // Record every assignment of self.Module_soloud.
  let current;
  Object.defineProperty(ctx, 'Module_soloud', {
    get: () => current,
    set: (v) => {
      current = v;
      if (typeof v === 'object' && v !== null) {
        published.push({ guarded: v.__flutterSoloudCallGuard || null });
      }
    },
    configurable: true,
  });
  vm.runInContext(initSource, ctx);
  return ctx.flutter_soloud_ready.then(
    () => ({ ok: true, loaded, published, logs }),
    (error) => ({ ok: false, error: String(error), loaded, published, logs }),
  );
}

async function initFlow() {
  const good = await runInit(true);
  assert.ok(good.ok, `init failed: ${good.error}`);
  assert.strictEqual(good.published.length, 1, 'module published once');
  assert.ok(good.published[0].guarded, 'module was guarded before publication');
  assert.ok(good.published[0].guarded.wrapped > 0);
  assert.ok(good.logs.some((l) => l.includes('call guard v1 installed')), 'guard install logged');

  const bad = await runInit(false);
  assert.ok(!bad.ok, 'missing guard script must reject flutter_soloud_ready');
  assert.ok(bad.error.includes('flutter_soloud_call_guard.js'), `error names the guard: ${bad.error}`);
  assert.strictEqual(bad.published.length, 0, 'unguarded module must not be published');
  return {
    good: { loaded: good.loaded.map((s) => path.basename(s)), wrapped: good.published[0].guarded.wrapped },
    missingGuard: { rejected: true, published: bad.published.length },
  };
}

(async () => {
  const results = {
    realStGlue: await guardOnRealGlue(),
    asyncifyShape: guardOnAsyncifyShape(),
    initSoloud: await initFlow(),
  };
  console.log(JSON.stringify(results, null, 1));
  console.log('RESULT node contract PASS');
})().catch((e) => {
  console.error(e);
  console.log('RESULT node contract FAIL');
  process.exit(1);
});
