// fork: Signalsmith Stretch in the web build's WASM module, for GPhil's
// tempo-curve playback. The C side is src/fork/fork_stretch_web.cpp; see
// FORK_MAINTENANCE.md ("Web time stretch").
//
// The stretch and its buffers live in the module and are reached through an
// integer handle; C++ checks every frame range. Heap views are never kept:
// each read or write takes a fresh `Module_soloud.HEAPF32` after the last
// call that might grow the heap, and checks that it covers the range.
import 'dart:js_interop';
import 'dart:js_interop_unsafe';
import 'dart:typed_data';

import 'package:flutter_soloud/src/bindings/js_extension.dart'
    show moduleSoloudInstance, wasmGetI32Value, wasmHeapF32;
import 'package:flutter_soloud/src/fork/fork_stretch_js.dart';

/// The `gphil_stretch_*` version this file was written for.
const int _apiVersion = 2;

/// The module's limits (src/fork/fork_stretch_web.cpp).
const int _maxChannels = 8;
const double _minSampleRate = 8000;
const double _maxSampleRate = 384000;
const int _maxFrames = 1 << 20;

/// The module's status codes.
const int _badArgs = -1;
const int _outOfMemory = -2;
const int _limit = -3;

const List<String> _requiredExports = [
  '_gphil_stretch_api_version',
  '_gphil_stretch_create',
  '_gphil_stretch_input',
  '_gphil_stretch_process',
  '_gphil_stretch_seek',
  '_gphil_stretch_reset',
  '_gphil_stretch_flush',
  '_gphil_stretch_begin_output',
  '_gphil_stretch_append',
  '_gphil_stretch_input_latency',
  '_gphil_stretch_output_latency',
  '_gphil_stretch_dispose',
  'getValue',
  'HEAPF32',
];

/// A failure inside the web build's stretch: the module is out of memory,
/// a limit was reached (32 stretches, 256 MiB of stretch buffers), or a
/// stretch call rejected its arguments.
final class ForkStretchException implements Exception {
  /// A failure described by [message].
  const ForkStretchException(this.message);

  /// What failed.
  final String message;
  @override
  String toString() => 'ForkStretchException: $message';
}

/// Decoded planar audio the stretch reads from, held as JS `Float32Array`s
/// so each block is copied into the WASM heap without passing through Dart.
///
/// Pass the channel arrays of a WebAudio `AudioBuffer` (`getChannelData`)
/// as they come: they are JS-backed already, so nothing is copied here.
final class ForkStretchSource {
  /// Wraps [channels], one array per channel, all of the same length.
  ForkStretchSource(List<Float32List> channels)
      : _channels = [
          for (final channel in channels) ForkFloat32Array(channel.toJS),
        ],
        frames = channels.isEmpty ? 0 : channels.first.length {
    if (channels.isEmpty) {
      throw ArgumentError.value(channels, 'channels', 'is empty');
    }
    for (final channel in channels) {
      if (channel.length != frames) {
        throw ArgumentError.value(
          channels,
          'channels',
          'have different lengths',
        );
      }
    }
  }

  final List<ForkFloat32Array> _channels;

  /// Frames per channel.
  final int frames;

  /// The number of channels.
  int get channels => _channels.length;
}

/// One Signalsmith Stretch instance in the web build's WASM module.
///
/// The calls match the app's native stretch kernel: planar [process] and
/// [flush] output stays in the module, [appendProcessed] and [appendFlushed]
/// interleave it (sanitized: non-finite samples become 0, the rest are
/// clamped to [-1, 1]) into an output that [beginOutput] opens, and
/// [takeOutput] returns a copy of it.
///
/// The contract:
/// - Readiness: [isAvailable] is false while the WASM module is still
///   loading, and is checked again on the next call; once the module is
///   loaded it is false for that module when it lacks an export or reports
///   another `gphil_stretch_api_version`. [create] returns null when it is
///   false.
/// - Limits: 1 to 8 channels, 8 to 384 kHz, at most 1048576 frames per
///   call, at most 32 stretches alive and 256 MiB of stretch buffers over
///   all of them. A frame count outside the range throws a [RangeError]; the
///   other limits throw [ForkStretchException].
/// - Allocation failure: throws [ForkStretchException] and leaves the
///   stretch as it was. The module probes the stretch's own allocations
///   before it creates one, so an exhausted heap refuses [create] instead of
///   aborting the module.
/// - Copies: nothing returned holds a heap view. [takeOutput] returns a
///   copy of exactly the frames asked for.
/// - Independence: stretches share no state; any number of them (up to the
///   limit) may be used in any interleaving.
/// - Dispose: [dispose] frees everything and may run more than once; every
///   other call afterwards throws a [StateError].
final class ForkStretch {
  ForkStretch._(this.channels, this._handle)
      : inputLatency = wasmGphilStretchInputLatency(_handle),
        outputLatency = wasmGphilStretchOutputLatency(_handle);

  static JSObject? _checkedModule;
  static bool _checkedAvailable = false;

  /// Whether the loaded WASM module has the stretch exports at the version
  /// this binding expects. False while the module is still loading (no
  /// `Module_soloud`, or still the factory function), and checked again on
  /// the next call; for a loaded module the answer is kept.
  static bool get isAvailable {
    final module = moduleSoloudInstance;
    if (module == null || module.isA<JSFunction>()) {
      return false;
    }
    final checked = _checkedModule;
    if (checked != null && checked.strictEquals(module).toDart) {
      return _checkedAvailable;
    }
    final available = _requiredExports.every(module.has) &&
        wasmGphilStretchApiVersion() == _apiVersion;
    _checkedModule = module;
    _checkedAvailable = available;
    return available;
  }

  /// A new stretch, or null when the module is not ready or [channels] or
  /// [sampleRate] is outside the module's limits. Throws
  /// [ForkStretchException] when the module is out of memory or already
  /// holds 32 stretches.
  static ForkStretch? create({
    required int channels,
    required double sampleRate,
  }) {
    if (!isAvailable ||
        channels < 1 ||
        channels > _maxChannels ||
        !(sampleRate >= _minSampleRate && sampleRate <= _maxSampleRate)) {
      return null;
    }
    final handle = wasmGphilStretchCreate(channels, sampleRate);
    if (handle == _badArgs) {
      return null;
    }
    _check(handle, 'gphil_stretch_create');
    return ForkStretch._(channels, handle);
  }

  /// The number of channels the stretch was created with.
  final int channels;

  /// The stretch's input latency, in frames.
  final int inputLatency;

  /// The stretch's output latency, in frames.
  final int outputLatency;

  int _handle;
  int _processedFrames = 0;
  int _flushedProduced = 0;
  int _outputPtr = 0;
  int _outputFrames = 0;

  /// Whether [dispose] has run; every other call then throws a
  /// [StateError].
  bool get isDisposed => _handle == 0;

  void _checkLive() {
    if (_handle == 0) {
      throw StateError('ForkStretch is disposed');
    }
  }

  /// Returns [status] when it is not an error code.
  static int _check(int status, String call) {
    if (status >= 0) {
      return status;
    }
    throw ForkStretchException(switch (status) {
      _outOfMemory => '$call: the WASM module is out of memory',
      _limit => '$call: the stretch limit is reached (32 stretches, '
          '256 MiB of stretch buffers)',
      _ => '$call rejected its arguments (status $status)',
    });
  }

  static void _checkFrames(int frames, String name) {
    RangeError.checkValueInInterval(frames, 0, _maxFrames, name);
  }

  /// The WASM heap as floats, fresh, covering float indices up to [end].
  ///
  /// In the multi-threaded build a heap growth replaces the memory buffer,
  /// but `Module_soloud.HEAPF32` follows only once the glue refreshes its
  /// views; its `getValue` does that first, so it runs before the read.
  static ForkFloat32Array _heapCovering(int ptr, int end) {
    wasmGetI32Value(ptr, 'i32');
    final heap = ForkFloat32Array(wasmHeapF32);
    if (heap.length < end) {
      throw ForkStretchException(
        'the WASM heap view ends at ${heap.length} floats, before $end',
      );
    }
    return heap;
  }

  /// Opens the module's input for [stride] frames per channel (zeroed) and
  /// copies [frames] frames of [source] from [sourceStart] into each
  /// channel.
  void _writeInput(
    ForkStretchSource source,
    int sourceStart,
    int frames,
    int stride,
  ) {
    if (source.channels != channels) {
      throw ArgumentError.value(
        source.channels,
        'source.channels',
        'does not match $channels',
      );
    }
    if (sourceStart < 0 ||
        frames < 0 ||
        frames > stride ||
        sourceStart > source.frames - frames) {
      throw RangeError(
        'source range $sourceStart+$frames is outside ${source.frames} '
        'frames or longer than the $stride input frames',
      );
    }
    final ptr = _check(
      wasmGphilStretchInput(_handle, stride),
      'gphil_stretch_input',
    );
    if (frames == 0 || ptr == 0) {
      return;
    }
    final base = ptr >> 2;
    final heap = _heapCovering(ptr, base + channels * stride);
    for (var c = 0; c < channels; c++) {
      heap.set(
        source._channels[c].subarray(sourceStart, sourceStart + frames),
        base + c * stride,
      );
    }
  }

  /// Stretches [sourceFrames] frames of [source] from [sourceStart],
  /// followed by silence up to [inputFrames], into [outputFrames] planar
  /// frames kept in the module, and returns the frames produced.
  int process({
    required ForkStretchSource source,
    required int sourceStart,
    required int sourceFrames,
    required int inputFrames,
    required int outputFrames,
    required double rate,
  }) {
    _checkLive();
    _checkFrames(inputFrames, 'inputFrames');
    _checkFrames(outputFrames, 'outputFrames');
    if (inputFrames > 0) {
      _writeInput(source, sourceStart, sourceFrames, inputFrames);
    }
    final produced = _check(
      wasmGphilStretchProcess(_handle, inputFrames, outputFrames, rate),
      'gphil_stretch_process',
    );
    _processedFrames = outputFrames;
    return produced;
  }

  /// Primes the stretch with [frames] frames of [source] from
  /// [sourceStart]; 0 frames just resets it.
  void seek({
    required ForkStretchSource source,
    required int sourceStart,
    required int frames,
    required double rate,
  }) {
    _checkLive();
    _checkFrames(frames, 'frames');
    if (frames > 0) {
      _writeInput(source, sourceStart, frames, frames);
    }
    _check(wasmGphilStretchSeek(_handle, frames, rate), 'gphil_stretch_seek');
  }

  /// Clears the stretch's internal state without priming it.
  void reset() {
    _checkLive();
    _check(wasmGphilStretchReset(_handle), 'gphil_stretch_reset');
  }

  /// Flushes the stretch's remaining output, [outputFrames] planar frames,
  /// into the flush store, and returns the frames produced.
  int flush({required int outputFrames, required double rate}) {
    _checkLive();
    _checkFrames(outputFrames, 'outputFrames');
    return _flushedProduced = _check(
      wasmGphilStretchFlush(_handle, outputFrames, rate),
      'gphil_stretch_flush',
    );
  }

  /// Forgets the flush store.
  void clearFlushed() {
    _flushedProduced = 0;
  }

  /// Opens a zeroed interleaved output of [frames] frames.
  void beginOutput(int frames) {
    _checkLive();
    _checkFrames(frames, 'frames');
    _outputPtr = _check(
      wasmGphilStretchBeginOutput(_handle, frames),
      'gphil_stretch_begin_output',
    );
    _outputFrames = frames;
  }

  void _checkOutputRange(int destFrame, int frames) {
    if (destFrame < 0 || frames < 0 || destFrame > _outputFrames - frames) {
      throw RangeError(
        'output range $destFrame+$frames is outside $_outputFrames frames',
      );
    }
  }

  /// Interleaves the first [frames] frames of the last [process] output
  /// ([planarFrames] frames per channel) into the output at [destFrame].
  void appendProcessed({
    required int planarFrames,
    required int frames,
    required int destFrame,
  }) {
    _checkLive();
    if (frames <= 0) {
      return;
    }
    if (planarFrames != _processedFrames) {
      throw ArgumentError.value(
        planarFrames,
        'planarFrames',
        'does not match the last process ($_processedFrames)',
      );
    }
    if (frames > planarFrames) {
      throw RangeError(
        'processed range 0+$frames is outside $planarFrames frames',
      );
    }
    _checkOutputRange(destFrame, frames);
    _check(
      wasmGphilStretchAppend(_handle, 0, 0, frames, destFrame),
      'gphil_stretch_append',
    );
  }

  /// Copies [frames] frames of the flush store from [fromFrame] into the
  /// output at [destFrame].
  void appendFlushed({
    required int fromFrame,
    required int frames,
    required int destFrame,
  }) {
    _checkLive();
    if (_flushedProduced <= 0 || frames <= 0) {
      return;
    }
    if (fromFrame < 0 || fromFrame > _flushedProduced - frames) {
      throw RangeError(
        'flush range $fromFrame+$frames is outside $_flushedProduced frames',
      );
    }
    _checkOutputRange(destFrame, frames);
    _check(
      wasmGphilStretchAppend(_handle, 1, fromFrame, frames, destFrame),
      'gphil_stretch_append',
    );
  }

  /// A copy of the first [frames] frames of the output, interleaved. The
  /// copy holds no WASM memory.
  Float32List takeOutput(int frames) {
    _checkLive();
    if (frames < 0 || frames > _outputFrames) {
      throw RangeError('output frames $frames outside $_outputFrames');
    }
    final samples = frames * channels;
    if (samples == 0) {
      return Float32List(0);
    }
    final base = _outputPtr >> 2;
    // `slice` copies just these samples into a new, unshared buffer; never
    // convert the whole heap, which is a SharedArrayBuffer in the
    // multi-threaded build.
    return _heapCovering(_outputPtr, base + samples)
        .slice(base, base + samples)
        .toDart;
  }

  /// Frees the stretch and its buffers. Safe to call more than once.
  void dispose() {
    if (_handle == 0) {
      return;
    }
    wasmGphilStretchDispose(_handle);
    _handle = 0;
    _processedFrames = 0;
    _flushedProduced = 0;
    _outputPtr = 0;
    _outputFrames = 0;
  }
}
