/// Result codes and data shared by the Studio file codecs (src/capture/) and
/// their exports (src/fork/studio_codecs.cpp). Plain C: ffigen reads it
/// through fork_bindings.h.

#pragma once

#ifndef STUDIO_CODEC_TYPES_H
#define STUDIO_CODEC_TYPES_H

#include <stdint.h>

/// What went wrong, so a caller can tell a damaged file from a full disk.
typedef enum StudioCodecResult
{
  studioCodecOk = 0,
  /// A null or empty path, an output that exists already, an unknown handle.
  studioCodecInvalidArgument = 1,
  /// The source is not the expected format or is damaged, or a codec refused
  /// the audio.
  studioCodecDamagedAudio = 2,
  /// Ogg Opus only: a granule position or the pre-skip is missing or does not
  /// match the audio, so the exact length cannot be trusted. A file cut short
  /// before its last page reports this too.
  studioCodecMalformedGranule = 3,
  /// Opening, reading, writing, flushing, seeking or closing a file failed.
  studioCodecIoError = 4,
  /// Writing failed because the disk (or the user's quota) is full.
  studioCodecDiskFull = 5,
  /// Out of memory, or the file exceeds a limit that keeps memory bounded.
  studioCodecResourceLimit = 6,
  /// A valid file or parameter this build or these functions do not handle,
  /// including every call in a NO_XIPH_LIBS build.
  studioCodecUnsupported = 7,
  studioCodecCancelled = 8,
} StudioCodecResult;

typedef struct StudioMediaInfo
{
  uint32_t format;
  uint32_t sampleRate;
  uint32_t channels;
  uint64_t totalFrames;
} StudioMediaInfo;

/// Facts about an Ogg Opus file. Frame counts are per channel at 48 kHz.
typedef struct StudioOpusInfo
{
  /// Always 48000: Opus decodes at that rate.
  uint32_t sampleRate;
  uint32_t channels;
  /// Encoder start-up frames dropped from the beginning.
  uint32_t preSkip;
  /// Granule position of the last page.
  int64_t finalGranule;
  /// Frames the packets decode to, before any trimming.
  uint64_t rawDecodedFrames;
  /// Encoder padding dropped from the end.
  uint64_t endTrim;
  /// rawDecodedFrames - preSkip - endTrim.
  uint64_t playableFrames;
} StudioOpusInfo;

#endif // STUDIO_CODEC_TYPES_H
