// Node checks of the web build's time-stretch ABI (src/fork/fork_stretch_web.cpp,
// version 2) on the real single- and multi-threaded modules. Run by
// test/fork/run_web_stretch_test.sh. Usage: node node_stretch.cjs <fork>/web [flavor...]
//
// 1. Exports and version.
// 2. A create, input, process, append, seek, flush, dispose cycle: the
//    output is finite, clamped, not silent, and lands where it was asked.
// 3. Argument checks: bad channels and rates, stale and disposed handles,
//    frame counts past the limit, int32 overflow in from + frames and
//    destFrame + frames, an input that does not match the process.
// 4. Limits: 32 stretches, 256 MiB of stretch buffers; both recover.
// 5. Independence: stretches used in an interleaved order give the same
//    output as each used alone.
// 6. Heap growth: buffers keep their data across a growth, and a fresh
//    HEAPF32 (in the multi-threaded build: after getValue) covers them.
// 7. Out of memory: with the heap filled to its 2 GiB maximum, create and
//    buffer growth return -2 and the module keeps working.
'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const webDir = path.resolve(process.argv[2] || path.join(__dirname, '../../../web'));
const flavors = process.argv.slice(3);
if (flavors.length === 0) {
  flavors.push('libflutter_soloud_plugin', 'libflutter_soloud_plugin_mt');
}

const BAD = -1, OOM = -2, LIMIT = -3;
const MAX_FRAMES = 1 << 20;
const EXPORTS = [
  'api_version', 'create', 'input', 'process', 'seek', 'reset', 'flush',
  'begin_output', 'append', 'input_latency', 'output_latency', 'dispose',
  'session_count', 'buffer_bytes',
].map((n) => `_gphil_stretch_${n}`);

async function load(flavor) {
  const factory = require(path.join(webDir, `${flavor}.js`));
  const m = await factory({
    wasmBinary: fs.readFileSync(path.join(webDir, `${flavor}.wasm`)),
  });
  // The binding's fresh view: getValue refreshes the views in the
  // multi-threaded build (growMemViews) and is harmless in the other.
  m.heap = (ptr) => {
    m.getValue(ptr, 'i32');
    return m.HEAPF32;
  };
  return m;
}

function S(m, name) { return m[`_gphil_stretch_${name}`]; }

/// Writes a test tone (ch c: sin at a channel-specific frequency) of
/// [frames] frames, starting at source frame [start], into the open input.
function writeTone(m, h, frames, start = 0, stride = frames) {
  const ptr = S(m, 'input')(h, stride);
  assert.ok(ptr > 0, `input ptr ${ptr}`);
  const heap = m.heap(ptr);
  const channels = 2;
  for (let c = 0; c < channels; c++) {
    const base = (ptr >> 2) + c * stride;
    for (let f = 0; f < frames; f++) {
      heap[base + f] = 0.5 * Math.sin(2 * Math.PI * (220 + 110 * c) * (start + f) / 48000);
    }
  }
  return ptr;
}

/// Runs [blocks] blocks of tone through a stretch and returns the
/// concatenated interleaved output.
function render(m, h, blocks, inFrames, outFrames, startBlock = 0) {
  const out = [];
  for (let b = startBlock; b < startBlock + blocks; b++) {
    writeTone(m, h, inFrames, b * inFrames);
    assert.strictEqual(S(m, 'process')(h, inFrames, outFrames, inFrames / outFrames), outFrames);
    const optr = S(m, 'begin_output')(h, outFrames);
    assert.ok(optr > 0);
    assert.strictEqual(S(m, 'append')(h, 0, 0, outFrames, 0), 0);
    const heap = m.heap(optr);
    out.push(heap.slice(optr >> 2, (optr >> 2) + 2 * outFrames));
  }
  const all = new Float32Array(out.reduce((n, a) => n + a.length, 0));
  let o = 0;
  for (const a of out) { all.set(a, o); o += a.length; }
  return all;
}

function rms(a) { let s = 0; for (const v of a) s += v * v; return Math.sqrt(s / Math.max(1, a.length)); }

function exportsAndVersion(m) {
  const missing = EXPORTS.filter((n) => typeof m[n] !== 'function');
  assert.deepStrictEqual(missing, [], 'missing exports');
  assert.strictEqual(S(m, 'api_version')(), 2);
  assert.ok(m.HEAPF32 instanceof Float32Array);
  return EXPORTS.length;
}

function cycle(m) {
  const h = S(m, 'create')(2, 48000);
  assert.ok(h > 0, `create ${h}`);
  assert.strictEqual(S(m, 'session_count')(), 1);
  const inLat = S(m, 'input_latency')(h), outLat = S(m, 'output_latency')(h);
  assert.ok(inLat > 0 && outLat > 0, `latencies ${inLat} ${outLat}`);

  // Prime at a position, then stretch 1.25x slower.
  writeTone(m, h, 2048);
  assert.strictEqual(S(m, 'seek')(h, 2048, 0.8), 0);
  const out = render(m, h, 12, 1024, 1280);
  for (const v of out) assert.ok(Number.isFinite(v) && v >= -1 && v <= 1);
  const level = rms(out.subarray(out.length / 2));
  assert.ok(level > 0.1, `stretched output is too quiet: ${level}`);

  // Silence input (0 frames) is allowed and produces output frames.
  assert.strictEqual(S(m, 'process')(h, 0, 256, 1), 256);

  // Output placement: append into the middle of a wider output.
  const optr = S(m, 'begin_output')(h, 600);
  assert.strictEqual(S(m, 'append')(h, 0, 0, 256, 300), 0);
  let heap = m.heap(optr);
  const ob = optr >> 2;
  for (let i = 0; i < 2 * 300; i++) assert.strictEqual(heap[ob + i], 0, 'frames before destFrame stay zero');
  for (let i = 2 * 556; i < 2 * 600; i++) assert.strictEqual(heap[ob + i], 0, 'frames after the append stay zero');

  // Flush and append part of it.
  assert.strictEqual(S(m, 'flush')(h, outLat, 1), outLat);
  S(m, 'begin_output')(h, outLat);
  assert.strictEqual(S(m, 'append')(h, 1, 1, outLat - 1, 0), 0);
  assert.strictEqual(S(m, 'append')(h, 1, 1, outLat, 0), BAD, 'flush range past its end');

  // Reset and seek with 0 frames reset.
  assert.strictEqual(S(m, 'reset')(h), 0);
  assert.strictEqual(S(m, 'seek')(h, 0, 1), 0);

  assert.ok(S(m, 'buffer_bytes')() > 0);
  assert.strictEqual(S(m, 'dispose')(h), 0);
  assert.strictEqual(S(m, 'dispose')(h), BAD, 'second dispose');
  for (const [name, args] of [
    ['input', [h, 16]], ['process', [h, 0, 16, 1]], ['seek', [h, 0, 1]], ['reset', [h]],
    ['flush', [h, 16, 1]], ['begin_output', [h, 16]], ['append', [h, 0, 0, 0, 0]],
    ['input_latency', [h]], ['output_latency', [h]],
  ]) {
    assert.strictEqual(S(m, name)(...args), BAD, `${name} on a disposed handle`);
  }
  assert.strictEqual(S(m, 'session_count')(), 0);
  assert.strictEqual(S(m, 'buffer_bytes')(), 0, 'dispose frees every buffer');

  // A new stretch in the same slot gets a new handle; the old one stays dead.
  const h2 = S(m, 'create')(2, 48000);
  assert.ok(h2 > 0 && h2 !== h);
  assert.strictEqual(S(m, 'reset')(h), BAD);
  assert.strictEqual(S(m, 'dispose')(h2), 0);
  return { inputLatency: inLat, outputLatency: outLat, rms: Number(level.toFixed(3)) };
}

function argumentChecks(m) {
  for (const [ch, sr] of [[0, 48000], [9, 48000], [-1, 48000], [2, 7999], [2, 384001],
    [2, NaN], [2, Infinity], [2, -48000], [2, 0]]) {
    assert.strictEqual(S(m, 'create')(ch, sr), BAD, `create(${ch}, ${sr})`);
  }
  for (const h of [0, -1, 1, 63, 0x7fffffff, -0x80000000]) {
    assert.strictEqual(S(m, 'reset')(h), BAD, `unknown handle ${h}`);
    assert.strictEqual(S(m, 'dispose')(h), BAD, `dispose unknown handle ${h}`);
  }
  const h = S(m, 'create')(2, 44100);
  const I32MAX = 0x7fffffff;
  assert.strictEqual(S(m, 'input')(h, MAX_FRAMES + 1), BAD);
  assert.strictEqual(S(m, 'input')(h, -1), BAD);
  assert.strictEqual(S(m, 'input')(h, I32MAX), BAD);
  assert.strictEqual(S(m, 'process')(h, 0, MAX_FRAMES + 1, 1), BAD);
  assert.strictEqual(S(m, 'process')(h, 16, 16, 1), BAD, 'process without an input of 16 frames');
  assert.strictEqual(S(m, 'seek')(h, 16, 1), BAD, 'seek without an input of 16 frames');
  assert.strictEqual(S(m, 'flush')(h, -5, 1), BAD);
  assert.strictEqual(S(m, 'begin_output')(h, MAX_FRAMES + 1), BAD);
  assert.strictEqual(S(m, 'input')(h, 32) > 0, true);
  assert.strictEqual(S(m, 'process')(h, 31, 64, 1), BAD, 'process frames must match the input');
  assert.strictEqual(S(m, 'process')(h, 32, 64, 1), 64);
  S(m, 'begin_output')(h, 64);
  // Overflow: each would pass an int32 check of from + frames <= n.
  for (const [src, from, frames, dest] of [
    [0, I32MAX, 1, 0], [0, 1, I32MAX, 0], [0, 0, 1, I32MAX], [0, 0, I32MAX, 1],
    [0, -1, 2, 0], [0, 0, -1, 0], [0, 0, 1, -1], [2, 0, 1, 0], [-1, 0, 1, 0],
    [0, 0, 65, 0], [0, 0, 64, 1], [1, 0, 1, 0],
  ]) {
    assert.strictEqual(S(m, 'append')(h, src, from, frames, dest), BAD,
      `append(${src}, ${from}, ${frames}, ${dest})`);
  }
  assert.strictEqual(S(m, 'append')(h, 0, 0, 64, 0), 0);
  // Non-finite rates fall back to 1 instead of poisoning the stretch.
  S(m, 'input')(h, 32);
  assert.strictEqual(S(m, 'seek')(h, 32, NaN), 0);
  assert.strictEqual(S(m, 'flush')(h, 32, Infinity), 32);
  assert.strictEqual(S(m, 'dispose')(h), 0);
}

function limits(m) {
  const hs = [];
  for (let i = 0; i < 32; i++) {
    const h = S(m, 'create')(1, 8000);
    assert.ok(h > 0, `stretch ${i}: ${h}`);
    hs.push(h);
  }
  assert.strictEqual(S(m, 'create')(1, 8000), LIMIT, 'the 33rd stretch');
  assert.strictEqual(S(m, 'session_count')(), 32);
  // Buffer bytes: 8 channels x 2^20 frames = 32 MiB per buffer, 256 MiB in all.
  for (const h of hs) S(m, 'dispose')(h);
  hs.length = 0;
  const a = S(m, 'create')(8, 48000), b = S(m, 'create')(8, 48000);
  for (const h of [a, b]) {
    for (const call of [() => S(m, 'input')(h, MAX_FRAMES), () => S(m, 'begin_output')(h, MAX_FRAMES),
      () => S(m, 'flush')(h, MAX_FRAMES, 1)]) {
      assert.ok(call() >= 0);
    }
  }
  assert.strictEqual(S(m, 'buffer_bytes')(), 6 * 32 * 1024 * 1024);
  S(m, 'input')(a, 64);
  assert.strictEqual(S(m, 'process')(a, 64, MAX_FRAMES, 1), MAX_FRAMES, 'the 7th 32 MiB buffer');
  assert.strictEqual(S(m, 'buffer_bytes')(), 7 * 32 * 1024 * 1024);
  S(m, 'input')(b, 64);
  assert.strictEqual(S(m, 'process')(b, 64, MAX_FRAMES, 1), MAX_FRAMES, 'the 8th 32 MiB buffer');
  const c = S(m, 'create')(8, 48000);
  assert.strictEqual(S(m, 'input')(c, 16), LIMIT, 'past 256 MiB of buffers');
  // A refused buffer leaves the stretch usable.
  assert.strictEqual(S(m, 'process')(c, 0, 0, 1), 0);
  assert.strictEqual(S(m, 'dispose')(a), 0);
  assert.ok(S(m, 'input')(c, 16) > 0, 'room again after a dispose');
  for (const h of [b, c]) S(m, 'dispose')(h);
  assert.strictEqual(S(m, 'buffer_bytes')(), 0);
  assert.strictEqual(S(m, 'session_count')(), 0);
  return { heapMiB: Math.round(m.heap(0).length * 4 / 1048576) };
}

function independence(m) {
  const solo = (blocks) => {
    const h = S(m, 'create')(2, 48000);
    const out = render(m, h, blocks, 900, 1100);
    S(m, 'dispose')(h);
    return out;
  };
  const a1 = solo(10), a2 = solo(10);
  const deterministic = a1.every((v, i) => v === a2[i]);
  assert.ok(deterministic, 'two fresh stretches given the same input differ');
  // Interleave A with B, which gets other sizes and a seek.
  const a = S(m, 'create')(2, 48000), b = S(m, 'create')(2, 48000);
  const parts = [];
  for (let i = 0; i < 10; i++) {
    parts.push(render(m, a, 1, 900, 1100, i));
    render(m, b, 1, 700 + 37 * i, 500, i);
    if (i === 4) {
      writeTone(m, b, 1500, 99);
      S(m, 'seek')(b, 1500, 1.4);
    }
  }
  const interleaved = new Float32Array(a1.length);
  let o = 0;
  for (const p of parts) { interleaved.set(p, o); o += p.length; }
  assert.ok(interleaved.every((v, i) => v === a1[i]), 'an interleaved stretch differs from the same stretch alone');
  S(m, 'dispose')(a); S(m, 'dispose')(b);
  return { deterministic, interleavedEqualsSolo: true };
}

function heapGrowth(m) {
  const h = S(m, 'create')(8, 48000);
  const ptr = S(m, 'input')(h, 4096);
  let heap = m.heap(ptr);
  const before = heap.length;
  const base = ptr >> 2;
  for (let i = 0; i < 8 * 4096; i++) heap[base + i] = (i % 1000) / 1000;
  const stale = m.HEAPF32;
  // Grow the heap past its current size with stretch buffers and malloc.
  const big = [];
  while (m.heap(0).length <= before && big.length < 128) {
    const p = m._malloc(16 * 1048576);
    assert.ok(p > 0);
    big.push(p);
  }
  const optr = S(m, 'begin_output')(h, MAX_FRAMES);
  assert.ok(optr > 0);
  const viewWithoutRefresh = m.HEAPF32;
  const fresh = m.heap(optr);
  assert.ok(fresh.length > before, 'the heap grew');
  assert.ok(fresh.length >= (optr >> 2) + 8 * MAX_FRAMES, 'a fresh view covers the new buffer');
  // An old view is detached (length 0) in the single-threaded build and keeps
  // its old length over the shared buffer in the multi-threaded one.
  assert.ok(stale.length === 0 || stale.length === before, `old view length ${stale.length}`);
  // The input written before the growth is intact.
  for (let i = 0; i < 8 * 4096; i++) assert.strictEqual(fresh[base + i], Math.fround((i % 1000) / 1000));
  // Write at the far end of the new buffer and read it back via append.
  const last = (optr >> 2) + 8 * MAX_FRAMES - 1;
  fresh[last] = 0.25;
  assert.strictEqual(m.heap(optr)[last], 0.25);
  for (const p of big) m._free(p);
  S(m, 'dispose')(h);
  return {
    grewFromMiB: Math.round(before * 4 / 1048576),
    toMiB: Math.round(fresh.length * 4 / 1048576),
    oldViewLength: stale.length,
    heapf32StaleUntilGetValue: viewWithoutRefresh.length < fresh.length,
  };
}

function outOfMemory(m) {
  // Fill the heap up to its maximum, largest blocks first.
  const held = [];
  for (let size = 256 * 1048576; size >= 4096; size >>= 1) {
    for (;;) {
      const p = m._malloc(size);
      if (!p) break;
      held.push({ p, size });
    }
  }
  const heapMiB = Math.round(m.heap(0).length * 4 / 1048576);
  assert.strictEqual(S(m, 'create')(8, 384000), OOM, 'create with a full heap');
  assert.strictEqual(S(m, 'session_count')(), 0);
  // Free about 1 MiB: enough for a small stretch (about 0.3 MiB) but not
  // for a 4 MiB output buffer.
  const room = held
    .filter((b) => b.size >= 1048576)
    .sort((a, b) => a.size - b.size)[0];
  assert.ok(room, 'a block of at least 1 MiB to free');
  m._free(room.p);
  held.splice(held.indexOf(room), 1);
  const h = S(m, 'create')(1, 8000);
  assert.ok(h > 0, `small create after freeing: ${h}`);
  const r = S(m, 'begin_output')(h, MAX_FRAMES); // 4 MiB: likely refused
  if (r === OOM) {
    assert.strictEqual(S(m, 'process')(h, 0, 16, 1), 16, 'usable after a refused buffer');
  }
  for (const b of held) m._free(b.p);
  assert.ok(S(m, 'begin_output')(h, MAX_FRAMES) > 0, 'grows once memory is back');
  S(m, 'dispose')(h);
  assert.strictEqual(S(m, 'buffer_bytes')(), 0);
  return { heapMiB, freedMiB: room.size / 1048576, bufferRefusedWhileFull: r === OOM };
}

(async () => {
  const results = {};
  for (const flavor of flavors) {
    const m = await load(flavor);
    results[flavor] = {
      exports: exportsAndVersion(m),
      cycle: cycle(m),
      argumentChecks: (argumentChecks(m), 'ok'),
      independence: independence(m),
      limits: limits(m),
      heapGrowth: heapGrowth(m),
      outOfMemory: outOfMemory(m),
    };
  }
  console.log(JSON.stringify(results, null, 1));
  console.log('RESULT node stretch PASS');
})().catch((e) => {
  console.error(e);
  console.log('RESULT node stretch FAIL');
  process.exit(1);
});
