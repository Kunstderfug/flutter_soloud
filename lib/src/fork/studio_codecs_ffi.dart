import 'dart:ffi' as ffi;
import 'dart:typed_data';

import 'package:ffi/ffi.dart';
import 'package:flutter_soloud/src/bindings/flutter_soloud_ffigen.dart'
    as native;
import 'package:flutter_soloud/src/fork/studio_codec_types.dart';

void _check(native.StudioCodecResult result, String operation) {
  if (result != native.StudioCodecResult.studioCodecOk) {
    throw StudioCodecException(
      StudioCodecError.values[result.value],
      operation,
    );
  }
}

/// The native side reads up to the first NUL, so a path containing one would
/// name another file.
ffi.Pointer<ffi.Char> _path(String path, String operation, Arena arena) {
  if (path.isEmpty || path.contains('\u0000')) {
    throw StudioCodecException(StudioCodecError.invalidArgument, operation);
  }
  return path.toNativeUtf8(allocator: arena).cast();
}

StudioOpusFileInfo _info(native.StudioOpusInfo info) => StudioOpusFileInfo(
  sampleRate: info.sampleRate,
  channels: info.channels,
  preSkip: info.preSkip,
  finalGranule: info.finalGranule,
  rawDecodedFrames: info.rawDecodedFrames,
  endTrim: info.endTrim,
  playableFrames: info.playableFrames,
);

/// Writes the mono or stereo WAV at [wavPath] as FLAC to [flacPath].
///
/// The WAV holds 24-bit PCM, copied exactly, or 32-bit float, converted like
/// a 24-bit recording. [bitsPerSample] must be 24. Runs until the file is
/// written, so call it on a worker isolate; no engine is needed there.
///
/// [flacPath] must be a new file. When one exists there already, [wavPath]
/// itself under any name included, this throws
/// [StudioCodecError.invalidArgument] and leaves that file as it was. Any
/// other failure also throws a [StudioCodecException] and deletes the
/// unfinished [flacPath].
void studioEncodeWavToFlac(
  String wavPath,
  String flacPath, {
  int bitsPerSample = 24,
}) {
  const operation = 'studioEncodeWavToFlac';
  using((arena) {
    _check(
      native.studioEncodeWavToFlac(
        _path(wavPath, operation, arena),
        _path(flacPath, operation, arena),
        bitsPerSample,
      ),
      operation,
    );
  });
}

/// Writes the 48 kHz mono or stereo WAV at [wavPath] as Ogg Opus to
/// [opusPath], with exactly the same number of frames.
///
/// The WAV holds 24-bit PCM or 32-bit float. [bitrate] is 6000 to 510000
/// bits per second. Runs until the file is written, so call it on a worker
/// isolate; no engine is needed there.
///
/// [opusPath] must be a new file. When one exists there already, [wavPath]
/// itself under any name included, this throws
/// [StudioCodecError.invalidArgument] and leaves that file as it was. Any
/// other failure also throws a [StudioCodecException] and deletes the
/// unfinished [opusPath].
void studioEncodeWavToOpus(
  String wavPath,
  String opusPath, {
  int bitrate = 128000,
}) {
  const operation = 'studioEncodeWavToOpus';
  using((arena) {
    _check(
      native.studioEncodeWavToOpus(
        _path(wavPath, operation, arena),
        _path(opusPath, operation, arena),
        bitrate,
      ),
      operation,
    );
  });
}

/// Decodes the whole Ogg Opus file at [path] and checks that it yields the
/// frames its granule positions promise. Call it on a worker isolate.
///
/// Throws [StudioCodecException] when it does not, or cannot be read.
StudioOpusFileInfo studioCountOpusFrames(String path) {
  const operation = 'studioCountOpusFrames';
  return using((arena) {
    final info = arena<native.StudioOpusInfo>();
    _check(
      native.studioCountOpusFrames(_path(path, operation, arena), info),
      operation,
    );
    return _info(info.ref);
  });
}

/// Reads an Ogg Opus file as float samples, trimmed to its exact length, in
/// memory that does not grow with the file.
///
/// Use it on a worker isolate and always [close] it in a `finally`.
class StudioOpusDecoder {
  /// Opens the mono or stereo file at [path], checking its whole structure.
  ///
  /// Throws [StudioCodecException] when it is damaged or cannot be read.
  StudioOpusDecoder.open(String path) {
    const operation = 'StudioOpusDecoder.open';
    using((arena) {
      final handle = arena<ffi.Uint64>();
      final opened = arena<native.StudioOpusInfo>();
      _check(
        native.studioOpusDecoderOpen(
          _path(path, operation, arena),
          handle,
          opened,
        ),
        operation,
      );
      _handle = handle.value;
      info = _info(opened.ref);
    });
  }

  late final int _handle;
  bool _closed = false;

  /// What the file holds.
  late final StudioOpusFileInfo info;

  /// The next samples, interleaved: [maxFrames] frames, fewer only at the
  /// end, and none once everything was read.
  Float32List read(int maxFrames) {
    const operation = 'StudioOpusDecoder.read';
    if (_closed || maxFrames < 1) {
      throw const StudioCodecException(
        StudioCodecError.invalidArgument,
        operation,
      );
    }
    return using((arena) {
      final samples = arena<ffi.Float>(maxFrames * info.channels);
      final frames = arena<ffi.Uint32>();
      _check(
        native.studioOpusDecoderRead(_handle, samples, maxFrames, frames),
        operation,
      );
      return Float32List.fromList(
        samples.asTypedList(frames.value * info.channels),
      );
    });
  }

  /// Closes the file. Safe to call again.
  void close() {
    if (_closed) return;
    _closed = true;
    native.studioOpusDecoderClose(_handle);
  }
}
