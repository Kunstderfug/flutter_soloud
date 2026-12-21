// fork: the web build's time-stretch exports (src/fork/fork_stretch_web.cpp,
// ABI version 2). Private to lib/src/fork/fork_stretch_web.dart; see
// FORK_MAINTENANCE.md. web/check_wasm_exports.cjs checks that the built
// modules export every symbol named here.
// ignore_for_file: public_member_api_docs

import 'dart:js_interop';

@JS('Module_soloud._gphil_stretch_api_version')
external int wasmGphilStretchApiVersion();

@JS('Module_soloud._gphil_stretch_create')
external int wasmGphilStretchCreate(int channels, double sampleRate);

@JS('Module_soloud._gphil_stretch_input')
external int wasmGphilStretchInput(int handle, int frames);

@JS('Module_soloud._gphil_stretch_process')
external int wasmGphilStretchProcess(
  int handle,
  int inFrames,
  int outFrames,
  double rate,
);

@JS('Module_soloud._gphil_stretch_seek')
external int wasmGphilStretchSeek(int handle, int frames, double rate);

@JS('Module_soloud._gphil_stretch_reset')
external int wasmGphilStretchReset(int handle);

@JS('Module_soloud._gphil_stretch_flush')
external int wasmGphilStretchFlush(int handle, int outFrames, double rate);

@JS('Module_soloud._gphil_stretch_begin_output')
external int wasmGphilStretchBeginOutput(int handle, int frames);

@JS('Module_soloud._gphil_stretch_append')
external int wasmGphilStretchAppend(
  int handle,
  int source,
  int from,
  int frames,
  int destFrame,
);

@JS('Module_soloud._gphil_stretch_input_latency')
external int wasmGphilStretchInputLatency(int handle);

@JS('Module_soloud._gphil_stretch_output_latency')
external int wasmGphilStretchOutputLatency(int handle);

@JS('Module_soloud._gphil_stretch_dispose')
external int wasmGphilStretchDispose(int handle);

@JS('Module_soloud._gphil_stretch_session_count')
external int wasmGphilStretchSessionCount();

@JS('Module_soloud._gphil_stretch_buffer_bytes')
external int wasmGphilStretchBufferBytes();

/// The `length`, `subarray`, `set` and `slice` calls of a JS
/// `Float32Array`, which `dart:js_interop` does not declare.
extension type ForkFloat32Array(JSFloat32Array _) implements JSFloat32Array {
  external int get length;
  external ForkFloat32Array subarray(int begin, int end);
  external void set(JSFloat32Array source, int offset);
  external ForkFloat32Array slice(int begin, int end);
}
