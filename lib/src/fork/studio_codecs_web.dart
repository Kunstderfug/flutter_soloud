import 'dart:typed_data';

import 'package:flutter_soloud/src/fork/studio_codec_types.dart';

Never _unsupported(String operation) =>
    throw StudioCodecException(StudioCodecError.unsupported, operation);

/// Native only: throws [StudioCodecError.unsupported] on the web.
void studioEncodeWavToFlac(
  String wavPath,
  String flacPath, {
  int bitsPerSample = 24,
}) => _unsupported('studioEncodeWavToFlac');

/// Native only: throws [StudioCodecError.unsupported] on the web.
void studioEncodeWavToOpus(
  String wavPath,
  String opusPath, {
  int bitrate = 128000,
}) => _unsupported('studioEncodeWavToOpus');

/// Native only: throws [StudioCodecError.unsupported] on the web.
StudioOpusFileInfo studioCountOpusFrames(String path) =>
    _unsupported('studioCountOpusFrames');

/// Native only: opening throws [StudioCodecError.unsupported] on the web.
class StudioOpusDecoder {
  /// Always throws on the web.
  StudioOpusDecoder.open(String path) {
    _unsupported('StudioOpusDecoder.open $path');
  }

  /// Native only.
  StudioOpusFileInfo get info => _unsupported('StudioOpusDecoder.info');

  /// Native only.
  Float32List read(int maxFrames) => _unsupported('StudioOpusDecoder.read');

  /// Nothing to release on the web.
  void close() {}
}

/// File-only decoding is unavailable on the web.
abstract final class StudioMediaDecoder {
  /// Native only.
  static int createToken() => _unsupported('createToken');

  /// Native only.
  static StudioMediaInfo openToken(
    int handle,
    String path,
    StudioMediaFormat format, {
    bool strictImportValidation = false,
    bool buildSeekTable = false,
  }) => _unsupported('openToken');

  /// Native only.
  static StudioMediaReadResult read(
    int handle,
    int maxFrames, {
    int seekFrame = -1,
  }) => _unsupported('read');

  /// Native only.
  static void cancel(int handle) => _unsupported('cancel');

  /// Native only.
  static void close(int handle) => _unsupported('close');
}
