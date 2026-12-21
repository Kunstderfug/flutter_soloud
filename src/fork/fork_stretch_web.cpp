// fork: the web build's time-stretch entry points, for GPhil's tempo-curve
// playback. The same Signalsmith Stretch calls as the app's native bridges
// (SignalsmithStretchBridge.mm and its Windows twin), over the stretch
// headers the web build already compiles for SoLoud's stretch filter.
//
// Web only: native builds use the app's own bridges, and this file compiles
// to an empty unit there. The Dart side is lib/src/fork/fork_stretch_web.dart.
// See FORK_MAINTENANCE.md ("Web time stretch").
//
// Safety rules of this ABI (version 2):
// - A stretch is an opaque integer handle (a slot and a generation), never a
//   pointer, so a stale or disposed handle is refused with -1 instead of
//   touching freed memory.
// - Every buffer belongs to its stretch, and C++ knows its size. Dart only
//   writes the input and reads the output through the pointers these calls
//   return, and every frame range is checked here in 64-bit arithmetic.
// - Sizes are capped (channels, sample rate, frames per buffer, sessions and
//   buffer bytes over all sessions). A failed allocation returns -2 and
//   leaves the stretch as it was; Signalsmith's own allocations are probed
//   first, because a failed `new` in a build without exceptions aborts the
//   whole module.
// - Stretches share nothing, so overlapping sessions are independent.
// - Main thread only: the multi-threaded build's audio worklet never calls
//   these entry points.
//
// All buffers are planar (channel-major): channel c of a buffer of N frames
// starts at c * N. The output that begin_output opens is interleaved.
#ifdef __EMSCRIPTEN__
#include "soloud_common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#include "../filters/signalsmith-stretch/signalsmith-stretch.h"

namespace
{
  constexpr int32_t kApiVersion = 2;

  constexpr int32_t kOk = 0;
  constexpr int32_t kBadArgs = -1;
  constexpr int32_t kOutOfMemory = -2;
  constexpr int32_t kLimit = -3;

  constexpr int32_t kMaxChannels = 8;
  constexpr double kMinSampleRate = 8000.0;
  constexpr double kMaxSampleRate = 384000.0;
  /// Frames per channel in any one buffer (about 22 s at 48 kHz).
  constexpr int64_t kMaxFrames = int64_t(1) << 20;
  constexpr int32_t kSlotBits = 6;
  constexpr int32_t kMaxSessions = 32; // <= 1 << kSlotBits
  constexpr int32_t kMaxGeneration = (1 << 24) - 1;
  /// The bytes all stretches' buffers may hold together.
  constexpr int64_t kMaxBufferBytes = int64_t(256) << 20;

  /// A planar input buffer as the stretch reads it; no data reads as silence.
  struct InView
  {
    const float *data;
    int32_t frames;
    struct Channel
    {
      const float *samples;
      float operator[](int32_t i) const { return samples ? samples[i] : 0.0f; }
    };
    Channel operator[](int32_t c) const
    {
      return Channel{(data && frames > 0) ? data + (size_t)c * (size_t)frames
                                          : nullptr};
    }
  };

  /// A planar output buffer as the stretch writes it.
  struct OutView
  {
    float *data;
    int32_t frames;
    struct Channel
    {
      float *samples;
      float &operator[](int32_t i) { return samples[i]; }
    };
    Channel operator[](int32_t c) const
    {
      return Channel{data + (size_t)c * (size_t)frames};
    }
  };

  int64_t gBufferBytes = 0;

  /// A float buffer owned by one stretch. It only grows; its bytes count
  /// against kMaxBufferBytes until it is freed.
  struct Buffer
  {
    float *data = nullptr;
    int64_t capacity = 0; // floats

    /// Makes room for [floats] floats; the contents are not kept.
    int32_t ensure(int64_t floats)
    {
      if (floats <= capacity)
        return kOk;
      const int64_t grow = floats - capacity;
      if (gBufferBytes + grow * (int64_t)sizeof(float) > kMaxBufferBytes)
        return kLimit;
      auto *p = static_cast<float *>(std::malloc((size_t)floats * sizeof(float)));
      if (!p)
        return kOutOfMemory;
      release();
      data = p;
      capacity = floats;
      gBufferBytes += floats * (int64_t)sizeof(float);
      return kOk;
    }

    void release()
    {
      if (data)
      {
        std::free(data);
        gBufferBytes -= capacity * (int64_t)sizeof(float);
      }
      data = nullptr;
      capacity = 0;
    }
  };

  struct StretchState
  {
    StretchState(int32_t channelCount, double sampleRate)
        : channels(channelCount)
    {
      stretch.presetDefault(channelCount, (float)sampleRate, false);
      stretch.reset();
    }
    ~StretchState()
    {
      input.release();
      processed.release();
      flushed.release();
      output.release();
    }

    const int32_t channels;
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    Buffer input, processed, flushed, output;
    int32_t inputFrames = 0;     // frames per channel written by Dart
    int32_t processedFrames = 0; // frames per channel of the last process
    int32_t flushedFrames = 0;   // frames per channel of the last flush
    int32_t outputFrames = 0;    // interleaved frames of the open output
  };

  struct Slot
  {
    StretchState *state = nullptr;
    int32_t generation = 0;
  };
  Slot gSlots[kMaxSessions];
  int32_t gSessions = 0;

  StretchState *lookup(int32_t handle)
  {
    if (handle <= 0)
      return nullptr;
    const int32_t slot = handle & ((1 << kSlotBits) - 1);
    const int32_t generation = handle >> kSlotBits;
    if (slot >= kMaxSessions || gSlots[slot].state == nullptr ||
        gSlots[slot].generation != generation)
      return nullptr;
    return gSlots[slot].state;
  }

  bool validFrames(int64_t frames) { return frames >= 0 && frames <= kMaxFrames; }

  float rateOf(double rate)
  {
    return (std::isfinite(rate) && rate > 0.0) ? (float)rate : 1.0f;
  }

  /// A bound on what presetDefault and reset allocate, about twice what
  /// emscripten's malloc reports for 1 to 8 channels at 8 to 384 kHz.
  int64_t stretchBytes(int32_t channels, double sampleRate)
  {
    return 65536 + (int64_t)std::ceil(sampleRate) * (16 + 8 * (int64_t)channels);
  }

  int32_t pointerOf(const float *p)
  {
    // A 32-bit module of at most 2 GiB: every address fits.
    return (int32_t)(uintptr_t)p;
  }
} // namespace

extern "C"
{
  /// The version of these entry points; lib/src/fork/fork_stretch_web.dart
  /// refuses a module whose version differs from the one it was written for.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_api_version() { return kApiVersion; }

  /// A new stretch for [channels] channels at [sampleRate]: a handle > 0, or
  /// -1 (bad arguments), -2 (out of memory) or -3 (too many stretches).
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_create(int32_t channels,
                                                 double sampleRate)
  {
    if (channels < 1 || channels > kMaxChannels || !std::isfinite(sampleRate) ||
        sampleRate < kMinSampleRate || sampleRate > kMaxSampleRate)
      return kBadArgs;
    int32_t slot = -1;
    for (int32_t i = 0; i < kMaxSessions; ++i)
    {
      if (gSlots[i].state == nullptr)
      {
        slot = i;
        break;
      }
    }
    if (slot < 0)
      return kLimit;
    // Probe the stretch's own allocations: a failing `new` would abort.
    // The volatile pointer stops the compiler from removing the unused
    // malloc/free pair and assuming the probe succeeded.
    void *volatile probe =
        std::malloc((size_t)stretchBytes(channels, sampleRate));
    if (!probe)
      return kOutOfMemory;
    std::free(probe);
    auto *state = new (std::nothrow) StretchState(channels, sampleRate);
    if (!state)
      return kOutOfMemory;
    Slot &s = gSlots[slot];
    s.generation = s.generation >= kMaxGeneration ? 1 : s.generation + 1;
    s.state = state;
    ++gSessions;
    return (s.generation << kSlotBits) | slot;
  }

  /// Opens a zeroed planar input of [frames] frames per channel for the next
  /// process or seek, and returns its address (0 when [frames] is 0), or -1,
  /// -2 or -3. Dart writes channel c at address + 4 * c * frames.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_input(int32_t handle, int32_t frames)
  {
    auto *s = lookup(handle);
    if (!s || !validFrames(frames))
      return kBadArgs;
    const int64_t floats = (int64_t)s->channels * frames;
    const int32_t status = s->input.ensure(floats);
    if (status != kOk)
      return status;
    s->inputFrames = frames;
    if (floats == 0)
      return 0;
    std::memset(s->input.data, 0, (size_t)floats * sizeof(float));
    return pointerOf(s->input.data);
  }

  /// Stretches the [inFrames] frames of the open input (0 for silence, or
  /// exactly the frames given to gphil_stretch_input) into [outFrames]
  /// planar frames kept for append. Returns the frames produced, or -1, -2
  /// or -3. [rate] is accepted for parity with the native bridges; the
  /// stretch derives the rate from the frame counts.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_process(int32_t handle,
                                                  int32_t inFrames,
                                                  int32_t outFrames,
                                                  double rate)
  {
    auto *s = lookup(handle);
    if (!s || !validFrames(inFrames) || !validFrames(outFrames) ||
        (inFrames != 0 && inFrames != s->inputFrames))
      return kBadArgs;
    (void)rate;
    const int32_t status = s->processed.ensure((int64_t)s->channels * outFrames);
    if (status != kOk)
      return status;
    if (outFrames > 0)
    {
      s->stretch.process(InView{inFrames > 0 ? s->input.data : nullptr, inFrames},
                         inFrames, OutView{s->processed.data, outFrames},
                         outFrames);
    }
    s->processedFrames = outFrames;
    return outFrames;
  }

  /// Primes the stretch with the [frames] frames of the open input before a
  /// new position; 0 frames just resets it. Returns 0 or -1.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_seek(int32_t handle, int32_t frames,
                                               double rate)
  {
    auto *s = lookup(handle);
    if (!s || !validFrames(frames) || (frames != 0 && frames != s->inputFrames))
      return kBadArgs;
    if (frames == 0)
    {
      s->stretch.reset();
      return kOk;
    }
    s->stretch.seek(InView{s->input.data, frames}, frames, rateOf(rate));
    return kOk;
  }

  FFI_PLUGIN_EXPORT int32_t gphil_stretch_reset(int32_t handle)
  {
    auto *s = lookup(handle);
    if (!s)
      return kBadArgs;
    s->stretch.reset();
    return kOk;
  }

  /// Writes the stretch's remaining output, [outFrames] planar frames, into
  /// the flush store. Returns the frames produced, or -1, -2 or -3.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_flush(int32_t handle,
                                                int32_t outFrames, double rate)
  {
    auto *s = lookup(handle);
    if (!s || !validFrames(outFrames))
      return kBadArgs;
    const int32_t status = s->flushed.ensure((int64_t)s->channels * outFrames);
    if (status != kOk)
      return status;
    if (outFrames > 0)
      s->stretch.flush(OutView{s->flushed.data, outFrames}, outFrames,
                       rateOf(rate));
    s->flushedFrames = outFrames;
    return outFrames;
  }

  /// Opens a zeroed interleaved output of [frames] frames and returns its
  /// address (0 when [frames] is 0), or -1, -2 or -3.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_begin_output(int32_t handle,
                                                       int32_t frames)
  {
    auto *s = lookup(handle);
    if (!s || !validFrames(frames))
      return kBadArgs;
    const int64_t floats = (int64_t)s->channels * frames;
    const int32_t status = s->output.ensure(floats);
    if (status != kOk)
      return status;
    s->outputFrames = frames;
    if (floats == 0)
      return 0;
    std::memset(s->output.data, 0, (size_t)floats * sizeof(float));
    return pointerOf(s->output.data);
  }

  /// Interleaves [frames] frames, from frame [from], of the last process
  /// output ([source] 0) or the flush store ([source] 1) into the open
  /// output at frame [destFrame]. Samples that are not finite become 0 and
  /// the rest are clamped to [-1, 1]. Returns 0 or -1.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_append(int32_t handle, int32_t source,
                                                 int32_t from, int32_t frames,
                                                 int32_t destFrame)
  {
    auto *s = lookup(handle);
    if (!s || (source != 0 && source != 1))
      return kBadArgs;
    const Buffer &buffer = source == 0 ? s->processed : s->flushed;
    const int64_t planarFrames = source == 0 ? s->processedFrames : s->flushedFrames;
    if (from < 0 || frames < 0 || destFrame < 0 ||
        (int64_t)from + frames > planarFrames ||
        (int64_t)destFrame + frames > s->outputFrames)
      return kBadArgs;
    const int32_t channels = s->channels;
    for (int32_t c = 0; c < channels; ++c)
    {
      const float *src = buffer.data + (size_t)c * (size_t)planarFrames + from;
      float *out = s->output.data + (size_t)destFrame * channels + c;
      for (int32_t f = 0; f < frames; ++f)
      {
        const float v = src[f];
        out[(size_t)f * channels] =
            std::isfinite(v) ? std::min(1.0f, std::max(-1.0f, v)) : 0.0f;
      }
    }
    return kOk;
  }

  FFI_PLUGIN_EXPORT int32_t gphil_stretch_input_latency(int32_t handle)
  {
    auto *s = lookup(handle);
    return s ? std::max(0, s->stretch.inputLatency()) : kBadArgs;
  }

  FFI_PLUGIN_EXPORT int32_t gphil_stretch_output_latency(int32_t handle)
  {
    auto *s = lookup(handle);
    return s ? std::max(0, s->stretch.outputLatency()) : kBadArgs;
  }

  /// Frees the stretch and its buffers. Returns 0, or -1 for a handle that
  /// is unknown or already disposed.
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_dispose(int32_t handle)
  {
    if (!lookup(handle))
      return kBadArgs;
    Slot &s = gSlots[handle & ((1 << kSlotBits) - 1)];
    delete s.state;
    s.state = nullptr;
    --gSessions;
    return kOk;
  }

  /// How many stretches are alive (for tests and diagnostics).
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_session_count() { return gSessions; }

  /// The bytes all stretches' buffers hold (for tests and diagnostics).
  FFI_PLUGIN_EXPORT int32_t gphil_stretch_buffer_bytes()
  {
    return (int32_t)gBufferBytes;
  }
}
#endif
