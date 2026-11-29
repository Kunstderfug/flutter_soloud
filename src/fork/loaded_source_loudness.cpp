// Player's loaded-source loudness: BS.1770 K-weighted channel-summed power,
// measured in bounded steps from the float PCM a loaded sound already keeps
// in memory. Declared in player_fork_methods.inc; the exports are in
// fork_bindings.cpp. See loaded_source_loudness.h.
//
// Which sounds qualify: a Wav (planar mData, immutable once registered), or a
// TYPE_BUFFER_STREAM that is PRESERVED, has seen its end and holds all its PCM
// as floats: fed PCM_F32LE directly (the web's M4A/AAC path), or fed encoded
// bytes (BufferType::AUTO, the web's path for MP3, FLAC, Ogg, Opus and WAV)
// whose decoder has finished (see decodedInFull). Mono or stereo, 8 kHz to
// 384 kHz.
//
// Locking: a step copies at most kLoadedSourceLoudnessCopyFrames frames at a
// time while it holds sounds_mutex (and, for a stream, the stream's buffer
// mutex), both only tried, never waited for, and never the audio mutex. It
// filters the copy with no lock held, so the mixer, which takes the buffer
// mutex inside the audio mutex, never waits behind the K-weighting. Each copy
// and the final commit re-check the sound's identity: its load serial, its
// stream generation (a reset advances it) and its format.
#include "loaded_source_loudness.h"

#include "../filters/classical_k_weighting.h"
#include "../player.h"
#include "../soloud/include/soloud_wav.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace
{
  /// The next load serial. Starts at 1 and is never reset, so a serial is
  /// never reused within the process, even across engine restarts.
  std::atomic<uint64_t> gNextSerial{1};

#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
  std::atomic<void (*)(unsigned int)> gCopyHook{nullptr};
#endif

  /// What a qualifying sound keeps, valid only while its locks are held.
  struct SourceView
  {
    uint64_t serial = 0;
    uint64_t generation = 0;
    unsigned int sampleRate = 0;
    unsigned int channels = 0;
    unsigned int frameCount = 0;
    /// A Wav: channel c's frame f is planar[c * planarStride + f].
    const float *planar = nullptr;
    size_t planarStride = 0;
    /// A BufferStream: interleaved floats.
    const int8_t *interleavedBytes = nullptr;
  };

  /// sounds_mutex and, for a stream, its buffer mutex: both only tried.
  class SourceLock
  {
  public:
    explicit SourceLock(std::recursive_mutex &sounds)
        : mSounds(sounds, std::try_to_lock) {}

    bool ownsSounds() const { return mSounds.owns_lock(); }

    bool tryLockBuffer(std::recursive_mutex &buffer)
    {
      mBuffer = std::unique_lock<std::recursive_mutex>(buffer, std::try_to_lock);
      return mBuffer.owns_lock();
    }

  private:
    std::unique_lock<std::recursive_mutex> mSounds;
    std::unique_lock<std::recursive_mutex> mBuffer;
  };

  /// Whether an ended, PRESERVED [stream] already holds all its PCM as
  /// floats in mBuffer: either the stream was fed PCM_F32LE directly, or it
  /// was fed encoded bytes (BufferType::AUTO) and its decoder has nothing
  /// left to decode. Any other raw format is refused.
  ///
  /// On the web setDataIsEnded() drains the decoder before it returns, and
  /// there is no background thread. On native it may hand the rest to one.
  /// While that thread object is joinable it may still change the decoder,
  /// and hasPendingData() is not synchronised, so it is checked first and the
  /// stream refused.
  /// Callers hold sounds_mutex, which keeps addData, setDataIsEnded and
  /// resetBuffer out.
  bool decodedInFull(const SoLoud::BufferStream &stream)
  {
    if (stream.mPCMformat.dataType == PCM_F32LE)
      return stream.streamDecoder == nullptr;
    if (stream.mPCMformat.dataType != AUTO || stream.streamDecoder == nullptr)
      return false;
#ifndef __EMSCRIPTEN__
    if (stream.mBackgroundDecodeThread.joinable())
      return false;
#endif
    return !stream.streamDecoder->hasPendingData();
  }

  /// Describes [sound] when it keeps complete mono or stereo float PCM. The
  /// caller holds sounds_mutex through [lock]; for a stream this tries its
  /// buffer mutex into [lock] too.
  LoadedSourceLoudnessStatus describe(ActiveSound *sound, SourceLock &lock,
                                      SourceView &view)
  {
    view = SourceView{};
    if (sound == nullptr || sound->sound == nullptr || sound->forkSerial == 0)
      return loadedSourceLoudnessUnsupported;

    unsigned int channels = 0;
    float rate = 0.0f;
    uint64_t frames = 0;
    if (sound->soundType == TYPE_WAV)
    {
      auto *wav = static_cast<SoLoud::Wav *>(sound->sound.get());
      if (wav->mData == nullptr || wav->mActualSampleCount == 0 ||
          wav->mActualSampleCount > wav->mSampleCount)
        return loadedSourceLoudnessUnsupported;
      channels = wav->mChannels;
      rate = wav->mBaseSamplerate;
      frames = wav->mActualSampleCount;
      view.planar = wav->mData;
      view.planarStride = wav->mSampleCount;
    }
    else if (sound->soundType == TYPE_BUFFER_STREAM)
    {
      auto *stream = static_cast<SoLoud::BufferStream *>(sound->sound.get());
      if (!stream->isValid())
        return loadedSourceLoudnessUnsupported;
      if (!lock.tryLockBuffer(stream->mBuffer.bufferMutex))
        return loadedSourceLoudnessBusy;
      if (stream->mBuffer.bufferingType != BufferingType::PRESERVED ||
          !stream->dataIsEnded.load(std::memory_order_acquire) ||
          stream->mBuffer.getReadOffset() != 0 ||
          !decodedInFull(*stream))
        return loadedSourceLoudnessUnsupported;
      channels = stream->mChannels;
      rate = stream->mBaseSamplerate;
      if (channels < 1 || channels > 2)
        return loadedSourceLoudnessUnsupported;
      const size_t bytes = stream->mBuffer.getActiveSizeInBytes();
      const size_t frameBytes = sizeof(float) * channels;
      if (bytes % frameBytes != 0)
        return loadedSourceLoudnessUnsupported;
      frames = bytes / frameBytes;
      view.generation = stream->mFormatGeneration;
      view.interleavedBytes = stream->mBuffer.buffer.data();
    }
    else
    {
      return loadedSourceLoudnessUnsupported;
    }

    if (channels < 1 || channels > 2 || frames == 0 ||
        frames > std::numeric_limits<unsigned int>::max() ||
        !(rate >= static_cast<float>(soloud_fork::kLoadedSourceLoudnessMinRate) &&
          rate <= static_cast<float>(soloud_fork::kLoadedSourceLoudnessMaxRate)) ||
        rate != std::floor(rate))
      return loadedSourceLoudnessUnsupported;

    view.serial = sound->forkSerial;
    view.sampleRate = static_cast<unsigned int>(rate);
    view.channels = channels;
    view.frameCount = static_cast<unsigned int>(frames);
    return loadedSourceLoudnessOk;
  }

  bool sameSignature(const SourceView &a, const SourceView &b)
  {
    return a.serial == b.serial && a.generation == b.generation &&
           a.sampleRate == b.sampleRate && a.channels == b.channels &&
           a.frameCount == b.frameCount;
  }

  /// Copies [frames] interleaved frames from [first] into [out].
  void copyFrames(const SourceView &view, unsigned int first,
                  unsigned int frames, float *out)
  {
    const unsigned int channels = view.channels;
    if (view.planar != nullptr)
    {
      for (unsigned int c = 0; c < channels; c++)
      {
        const float *src = view.planar + c * view.planarStride + first;
        for (unsigned int f = 0; f < frames; f++)
          out[f * channels + c] = src[f];
      }
    }
    else
    {
      std::memcpy(out,
                  view.interleavedBytes +
                      static_cast<size_t>(first) * channels * sizeof(float),
                  static_cast<size_t>(frames) * channels * sizeof(float));
    }
  }
} // namespace

namespace soloud_fork
{
  unsigned int loadedSourceLoudnessBinFrames(unsigned int sampleRate) noexcept
  {
    const long long bin = std::llround(static_cast<double>(sampleRate) * 0.1);
    return bin < 1 ? 1u : static_cast<unsigned int>(bin);
  }

#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
  void setNextLoadedSourceSerialForTest(uint64_t next) noexcept
  {
    gNextSerial.store(next, std::memory_order_relaxed);
  }

  void setLoadedSourceLoudnessCopyHookForTest(void (*hook)(unsigned int)) noexcept
  {
    gCopyHook.store(hook, std::memory_order_release);
  }
#endif
} // namespace soloud_fork

uint64_t Player::nextLoadedSourceSerial() noexcept
{
  uint64_t next = gNextSerial.load(std::memory_order_relaxed);
  while (next != std::numeric_limits<uint64_t>::max())
  {
    if (gNextSerial.compare_exchange_weak(next, next + 1,
                                          std::memory_order_relaxed))
      return next;
  }
  return 0;
}

LoadedSourceLoudnessStatus Player::getLoadedSourcePcmInfo(
    unsigned int soundHash, uint64_t &serial, uint64_t &generation,
    unsigned int &sampleRate, unsigned int &channels, unsigned int &frameCount)
{
  serial = 0;
  generation = 0;
  sampleRate = 0;
  channels = 0;
  frameCount = 0;
  if (!mInited.load(std::memory_order_acquire))
    return loadedSourceLoudnessUnsupported;

  SourceLock lock(sounds_mutex);
  if (!lock.ownsSounds())
    return loadedSourceLoudnessBusy;
  ActiveSound *sound = findByHashUnlocked(soundHash);
  if (sound == nullptr)
    return loadedSourceLoudnessInvalidArgument;
  SourceView view;
  const LoadedSourceLoudnessStatus status = describe(sound, lock, view);
  if (status != loadedSourceLoudnessOk)
    return status;
  serial = view.serial;
  generation = view.generation;
  sampleRate = view.sampleRate;
  channels = view.channels;
  frameCount = view.frameCount;
  return loadedSourceLoudnessOk;
}

LoadedSourceLoudnessStatus Player::measureLoadedSourceLoudness(
    unsigned int soundHash, uint64_t serial, uint64_t generation,
    unsigned int startFrame, unsigned int frameCount, unsigned int binFrames,
    double *filterState, double *outPowers, unsigned int maxPowers,
    unsigned int &powersWritten)
{
  using namespace soloud_fork;
  powersWritten = 0;
  if (filterState == nullptr || outPowers == nullptr || serial == 0 ||
      frameCount == 0 || frameCount > kLoadedSourceLoudnessMaxStepFrames ||
      binFrames == 0)
    return loadedSourceLoudnessInvalidArgument;
  const uint64_t binsNeeded =
      (static_cast<uint64_t>(frameCount) + binFrames - 1) / binFrames;
  if (binsNeeded > maxPowers || binsNeeded > kLoadedSourceLoudnessMaxPowers)
    return loadedSourceLoudnessInvalidArgument;

  k_weighting::ChannelState state[2];
  for (unsigned int i = 0; i < kLoadedSourceLoudnessStateSize; i++)
  {
    if (!std::isfinite(filterState[i]))
      return loadedSourceLoudnessInvalidArgument;
    state[i / 4][i % 4] = filterState[i];
  }
  if (!mInited.load(std::memory_order_acquire))
    return loadedSourceLoudnessUnsupported;

  // Reads the pinned sound under its locks; [pinned] is filled by the first
  // call and every later one must match it.
  SourceView pinned;
  bool havePinned = false;
  auto withSource = [&](auto &&use) -> LoadedSourceLoudnessStatus
  {
    SourceLock lock(sounds_mutex);
    if (!lock.ownsSounds())
      return loadedSourceLoudnessBusy;
    ActiveSound *sound = findByHashUnlocked(soundHash);
    if (sound == nullptr || sound->forkSerial != serial)
      return loadedSourceLoudnessSourceChanged;
    SourceView view;
    const LoadedSourceLoudnessStatus status = describe(sound, lock, view);
    if (status == loadedSourceLoudnessBusy)
      return status;
    // The same load no longer keeps complete float PCM: only a reset does
    // that, and it is a change of source.
    if (status != loadedSourceLoudnessOk || view.generation != generation)
      return loadedSourceLoudnessSourceChanged;
    if (!havePinned)
    {
      pinned = view;
      havePinned = true;
    }
    else if (!sameSignature(view, pinned))
    {
      return loadedSourceLoudnessSourceChanged;
    }
    return use(view);
  };

  // The copy buffer is allocated at its largest before any lock is taken, so
  // the mixer never waits behind the allocator.
  std::vector<float> scratch(static_cast<size_t>(kLoadedSourceLoudnessCopyFrames) * 2);
  const unsigned int chunkFrames =
      std::min(frameCount, kLoadedSourceLoudnessCopyFrames);
  k_weighting::Design design;
  double powers[kLoadedSourceLoudnessMaxPowers];
  unsigned int bins = 0;
  double sum = 0.0;
  unsigned int filled = 0;

  for (unsigned int done = 0, chunk = 0; done < frameCount; chunk++)
  {
    const unsigned int frames = std::min(chunkFrames, frameCount - done);
    const LoadedSourceLoudnessStatus status = withSource(
        [&](const SourceView &view) -> LoadedSourceLoudnessStatus
        {
          // The step rules need the sound's rate and length: they are checked
          // under the first lock, before anything is copied.
          if (chunk == 0)
          {
            const uint64_t end = static_cast<uint64_t>(startFrame) + frameCount;
            if (binFrames != loadedSourceLoudnessBinFrames(view.sampleRate) ||
                startFrame % binFrames != 0 || end > view.frameCount ||
                (end < view.frameCount && frameCount % binFrames != 0))
              return loadedSourceLoudnessInvalidArgument;
          }
          copyFrames(view, startFrame + done, frames, scratch.data());
          return loadedSourceLoudnessOk;
        });
    if (status != loadedSourceLoudnessOk)
      return status;
#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
    if (auto hook = gCopyHook.load(std::memory_order_acquire))
      hook(chunk);
#endif
    if (chunk == 0)
      design = k_weighting::design(static_cast<double>(pinned.sampleRate));

    const unsigned int channels = pinned.channels;
    for (unsigned int f = 0; f < frames; f++)
    {
      for (unsigned int c = 0; c < channels; c++)
      {
        const float sample = scratch[static_cast<size_t>(f) * channels + c];
        const double x = std::isfinite(sample) ? static_cast<double>(sample) : 0.0;
        const double weighted = k_weighting::filter(design, state[c], x);
        sum += weighted * weighted;
      }
      if (++filled == binFrames)
      {
        powers[bins++] = sum / filled;
        sum = 0.0;
        filled = 0;
      }
    }
    done += frames;
  }
  // Only the step that ends the sound can end in a partial bin.
  if (filled > 0)
    powers[bins++] = sum / filled;

  // Nothing changed while the copies were filtered: commit, or write nothing.
  const LoadedSourceLoudnessStatus final = withSource(
      [](const SourceView &) { return loadedSourceLoudnessOk; });
  if (final != loadedSourceLoudnessOk)
    return final;
  for (unsigned int i = 0; i < bins; i++)
  {
    if (!std::isfinite(powers[i]) || powers[i] < 0.0)
      return loadedSourceLoudnessInvalidArgument;
  }
  for (unsigned int i = 0; i < kLoadedSourceLoudnessStateSize; i++)
  {
    if (!std::isfinite(state[i / 4][i % 4]))
      return loadedSourceLoudnessInvalidArgument;
  }
  for (unsigned int i = 0; i < kLoadedSourceLoudnessStateSize; i++)
    filterState[i] = state[i / 4][i % 4];
  std::memcpy(outPowers, powers, sizeof(double) * bins);
  powersWritten = bins;
  return loadedSourceLoudnessOk;
}
