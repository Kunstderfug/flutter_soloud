// The step rules of the loaded-source loudness measurement
// (src/fork/loaded_source_loudness.cpp), shared by its exports and tests.
//
// The measurement reads the float PCM a loaded sound already keeps in memory
// (a Wav's planar data, or a complete PRESERVED float BufferStream) and
// returns BS.1770 K-weighted channel-summed power per bin, so a caller can
// build a loudness envelope without decoding the file again and without
// copying the PCM out of the engine.
#pragma once

#ifndef FORK_LOADED_SOURCE_LOUDNESS_H
#define FORK_LOADED_SOURCE_LOUDNESS_H

#include <cstdint>

namespace soloud_fork
{
  /// The most frames one measurement step may cover.
  constexpr unsigned int kLoadedSourceLoudnessMaxStepFrames = 65536;

  /// Frames copied out under the locks at a time: 4096 stereo float frames
  /// are 32 KiB.
  constexpr unsigned int kLoadedSourceLoudnessCopyFrames = 4096;

  /// The lowest and highest sample rates measured.
  constexpr unsigned int kLoadedSourceLoudnessMinRate = 8000;
  constexpr unsigned int kLoadedSourceLoudnessMaxRate = 384000;

  /// The most bins one step can produce: ceil(65536 / 800), 800 frames being
  /// the 100 ms bin at the lowest rate.
  constexpr unsigned int kLoadedSourceLoudnessMaxPowers = 82;

  /// Doubles of filter state a step carries: two channels of two biquads.
  constexpr unsigned int kLoadedSourceLoudnessStateSize = 8;

  /// The 100 ms bin of [sampleRate], rounded half away from zero like Dart's
  /// `(rate * 0.1).round()`, at least one frame.
  unsigned int loadedSourceLoudnessBinFrames(unsigned int sampleRate) noexcept;

#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
  /// Sets the next serial Player::nextLoadedSourceSerial() hands out, to
  /// test the saturation near UINT64_MAX.
  void setNextLoadedSourceSerialForTest(uint64_t next) noexcept;

  /// Called by a measurement after it copies sub-chunk [chunkIndex] and has
  /// released the locks, before it filters the copy. Null disarms it.
  void setLoadedSourceLoudnessCopyHookForTest(void (*hook)(unsigned int chunkIndex)) noexcept;
#endif
} // namespace soloud_fork

#endif // FORK_LOADED_SOURCE_LOUDNESS_H
