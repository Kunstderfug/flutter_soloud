import 'dart:typed_data';

/// Why a Studio codec call failed. The values are those of the native
/// `StudioCodecResult`, in the same order.
enum StudioCodecError {
  /// Not a failure; never thrown.
  ok,

  /// An empty path, an output file that exists already, or a closed decoder.
  invalidArgument,

  /// The source is not the expected format or is damaged, or a codec refused
  /// the audio.
  damagedAudio,

  /// Ogg Opus only: a granule position or the pre-skip is missing or does
  /// not match the audio, so the exact length cannot be trusted. A file cut
  /// short before its last page reports this too.
  malformedGranule,

  /// Opening, reading, writing, flushing, seeking or closing a file failed.
  io,

  /// Writing failed because the disk (or the user's quota) is full.
  diskFull,

  /// Out of memory, or the file exceeds a limit that keeps memory bounded.
  resourceLimit,

  /// A file or parameter these functions do not handle, a build without the
  /// Xiph libraries, or the web.
  unsupported,

  /// The job was cancelled or its token was retired.
  cancelled,
}

/// Thrown by the Studio codec functions.
final class StudioCodecException implements Exception {
  /// Creates the exception for [error], raised by [operation].
  const StudioCodecException(this.error, this.operation);

  /// What went wrong.
  final StudioCodecError error;

  /// The call that failed.
  final String operation;

  @override
  String toString() => 'StudioCodecException: $operation: ${error.name}';
}

/// Facts about an Ogg Opus file. Frame counts are per channel at 48 kHz.
final class StudioOpusFileInfo {
  /// Creates the description of an Ogg Opus file.
  const StudioOpusFileInfo({
    required this.sampleRate,
    required this.channels,
    required this.preSkip,
    required this.finalGranule,
    required this.rawDecodedFrames,
    required this.endTrim,
    required this.playableFrames,
  });

  /// Always 48000: Opus decodes at that rate.
  final int sampleRate;

  /// 1 or 2.
  final int channels;

  /// Encoder start-up frames dropped from the beginning.
  final int preSkip;

  /// Granule position of the last page.
  final int finalGranule;

  /// Frames the packets decode to, before any trimming.
  final int rawDecodedFrames;

  /// Encoder padding dropped from the end.
  final int endTrim;

  /// `rawDecodedFrames - preSkip - endTrim`: the length of the audio.
  final int playableFrames;
}

/// Container expected by a Studio file job.
enum StudioMediaFormat {
  /// MPEG Layer III audio.
  mp3,

  /// MPEG-4 audio on Apple platforms.
  m4a,
}

/// Source format and gapless length of an opened decoder.
final class StudioMediaInfo {
  /// Creates a description of decoded PCM.
  const StudioMediaInfo({
    required this.format,
    required this.sampleRate,
    required this.channels,
    required this.totalFrames,
  });

  /// Verified container.
  final StudioMediaFormat format;

  /// Frames per second.
  final int sampleRate;

  /// Interleaved channels per frame.
  final int channels;

  /// Playable frames, or zero for an uncounted sequential MP3.
  final int totalFrames;
}

/// A batch of interleaved PCM owned by Dart.
final class StudioMediaReadResult {
  /// Creates a decoded batch.
  const StudioMediaReadResult({
    required this.samples,
    required this.frames,
    required this.skippedMp3Frames,
  });

  /// Exactly [frames] times the channel count samples.
  final Float32List samples;

  /// Frames decoded, zero at end of file.
  final int frames;

  /// Compressed frames skipped, including priming on the first strict read.
  final int skippedMp3Frames;
}
