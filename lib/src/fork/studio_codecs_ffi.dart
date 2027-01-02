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

/// File-only MP3 and Apple M4A decoding across isolates.
///
/// Create a token on the UI isolate, then open and read on one worker.
/// Always close the token in a finally block. Cancel and close may race the
/// worker. Both return without waiting for the file or codec.
abstract final class StudioMediaDecoder {
  /// Allocates a job without touching the file system.
  static int createToken() => using((arena) {
    final handle = arena<ffi.Uint64>();
    _check(native.studio_media_decoder_create_token(handle), 'createToken');
    return handle.value;
  });

  /// Opens [path] once. Strict imports inspect track layout and count MP3
  /// skips. Enable [buildSeekTable] for random access during export.
  static StudioMediaInfo openToken(
    int handle,
    String path,
    StudioMediaFormat format, {
    bool strictImportValidation = false,
    bool buildSeekTable = false,
  }) => using((arena) {
    const operation = 'openToken';
    final info = arena<native.StudioMediaInfo>();
    _check(
      native.studio_media_decoder_open_token(
        handle,
        _path(path, operation, arena),
        format.index + 1,
        strictImportValidation ? 1 : 0,
        buildSeekTable ? 1 : 0,
        info,
      ),
      operation,
    );
    return StudioMediaInfo(
      format: StudioMediaFormat.values[info.ref.format - 1],
      sampleRate: info.ref.sampleRate,
      channels: info.ref.channels,
      totalFrames: info.ref.totalFrames,
    );
  });

  /// Reads at most 256 KiB. A [seekFrame] of -1 continues the last read.
  static StudioMediaReadResult read(
    int handle,
    int maxFrames, {
    int seekFrame = -1,
  }) => using((arena) {
    const operation = 'read';
    final info = arena<native.StudioMediaInfo>();
    _check(native.studio_media_decoder_info(handle, info), operation);
    final channels = info.ref.channels;
    if (maxFrames <= 0 || maxFrames > 65536 ~/ channels || seekFrame < -1) {
      throw const StudioCodecException(
        StudioCodecError.invalidArgument,
        operation,
      );
    }
    final out = arena<ffi.Float>(maxFrames * channels);
    final frames = arena<ffi.Uint32>();
    final skipped = arena<ffi.Uint32>();
    _check(
      native.studio_media_decoder_read(
        handle,
        seekFrame,
        out,
        maxFrames,
        frames,
        skipped,
      ),
      operation,
    );
    return StudioMediaReadResult(
      samples: Float32List.fromList(out.asTypedList(frames.value * channels)),
      frames: frames.value,
      skippedMp3Frames: skipped.value,
    );
  });

  /// Requests cancellation, including while building a seek table.
  static void cancel(int handle) =>
      _check(native.studio_media_decoder_cancel(handle), 'cancel');

  /// Retires the token and queues disposal. Repeated closes are harmless.
  static void close(int handle) =>
      _check(native.studio_media_decoder_close(handle), 'close');
}
