#pragma once

#include "soloud/src/backend/miniaudio/miniaudio.h"

#include <array>
#include <cstdint>
#include <string>

constexpr unsigned int kStudioMaxCaptureLanes = 16;
constexpr uint64_t kStudioMaxTotalCaptureRingBytes = 64ULL * 1024 * 1024;

template<class Info>
struct CaptureBatch
{
    std::array<Info, kStudioMaxCaptureLanes> lanes{};
    unsigned count = 0;
    uint64_t frames = 0;
};

struct CaptureLaneConfig
{
    std::string path, mirrorPath;
    unsigned int channels;
    int offset;
    float gainDb;
};

constexpr unsigned int kStudioMaxInputChannels = 64;

// Miniaudio sizes its capture intermediary buffer in 32 bits. Routed
// callbacks can have more channels than the 64 we allow users to select.
constexpr unsigned int kStudioMaxCaptureBufferFrames = 65536;
static_assert(kStudioMaxCaptureBufferFrames <=
              UINT32_MAX / MA_MAX_CHANNELS / sizeof(float));

inline std::string captureDeviceUid(const ma_device_id &id)
{
#if defined(MA_HAS_COREAUDIO)
  size_t length = 0;
  while (length < sizeof(id.coreaudio) && id.coreaudio[length] != 0)
    ++length;
  return std::string(id.coreaudio, length);
#else
  constexpr char hex[] = "0123456789abcdef";
  const auto *bytes = reinterpret_cast<const unsigned char *>(&id);
  std::string uid(sizeof(id) * 2, '0');
  for (size_t i = 0; i < sizeof(id); ++i)
  {
    uid[i * 2] = hex[bytes[i] >> 4];
    uid[i * 2 + 1] = hex[bytes[i] & 15];
  }
  return uid;
#endif
}

enum CaptureMirrorFormat
{
  captureMirrorNone = 0,
  captureMirrorFlac = 1,
  captureMirrorWavPack = 2,
  captureMirrorOpus = 3,
};

// What a session writes. The defaults are the first capture exports' format:
// a 32-bit float WAV, and a mirror scaled the way it always was.
struct CaptureFormat
{
  unsigned int wavBitsPerSample = 32;
  unsigned int mirrorFormat = captureMirrorNone;
  unsigned int mirrorBitsPerSample = 0;
  unsigned int mirrorBitrate = 0;
  // Set by the V2 exports: a FLAC or Opus mirror takes the same 24-bit
  // samples as a 24-bit WAV (pcm24.h), and an unusable format is refused
  // instead of recording without a mirror.
  bool strict = false;
  int inputChannelOffset = -1;
  const char *expectedDeviceUid = nullptr; // Borrowed only during start.
  bool listenOnly = false;
};

struct CaptureDevice
{
  char *name;
  unsigned int isDefault;
  unsigned int id;
  ma_device_id deviceId;
  // Device IDs are meaningful only on the backend that supplied them.
  ma_backend backend = ma_backend_null;
  // Input channels the hardware offers, limited to 2 in V2 and 64 in V3; 0 when not known or
  // not asked for.
  unsigned int nativeChannels = 0;
};

// CaptureDevice.nativeChannels for a device miniaudio described in detail. A
// format with 0 channels takes any number, which says nothing about the
// hardware.
inline unsigned int captureNativeChannels(const ma_device_info &info)
{
  unsigned int channels = 0;
  for (ma_uint32 i = 0; i < info.nativeDataFormatCount &&
                        i < sizeof(info.nativeDataFormats) /
                                sizeof(info.nativeDataFormats[0]);
       ++i)
  {
    if (info.nativeDataFormats[i].channels == 0)
      return 0;
    if (info.nativeDataFormats[i].channels > channels)
      channels = info.nativeDataFormats[i].channels;
  }
  return channels > 2 ? 2 : channels;
}

inline unsigned int captureNativeChannelsUnclamped(const ma_device_info &info)
{
  unsigned int width = 0;
  for (ma_uint32 i = 0; i < info.nativeDataFormatCount &&
                        i < sizeof(info.nativeDataFormats) /
                                sizeof(info.nativeDataFormats[0]); ++i)
  {
    const auto channels = info.nativeDataFormats[i].channels;
    if (channels == 0)
      return 0;
    if (channels > width)
      width = channels;
  }
  return width > kStudioMaxInputChannels ? kStudioMaxInputChannels : width;
}

struct CaptureStartInfo
{
  unsigned int sampleRate;
  unsigned int channels;
  uint64_t sessionStartHostTimeNanos;
  uint64_t captureStartHostTimeNanos;
  unsigned int mirrorFormat;
  bool mirrorActive;
};

struct CaptureStopInfo
{
  unsigned int sampleRate;
  unsigned int channels;
  uint64_t frameCount;
  uint64_t sessionStartHostTimeNanos;
  uint64_t captureStartHostTimeNanos;
  uint64_t firstInputBufferHostTimeNanos;
  uint64_t firstInputBufferFrameIndex;
  uint64_t captureStopHostTimeNanos;
  unsigned int mirrorFormat;
  bool mirrorSucceeded;
  uint64_t mirrorFrameCount;
  uint64_t writerOverflowFrames;
  uint64_t writerSilenceFrames;
  bool writerFailed;
};

struct CaptureClockInfo
{
  uint64_t hostTimeNanos;
  uint64_t sessionStartHostTimeNanos;
  unsigned int sampleRate;
  // Frames in the take so far. Frames dropped while paused are not counted,
  // so this stops moving during a pause and equals the take's frame count.
  uint64_t inputDeviceFrame;
  // Pause facts (getCaptureClockSnapshotWithPause). All zero/false until the
  // session is first paused.
  bool paused = false;
  // Paused time so far: every finished pause plus the current one.
  uint64_t pausedNanos = 0;
  unsigned int pauseCount = 0;
  uint64_t lastPauseHostTimeNanos = 0;
  uint64_t lastResumeHostTimeNanos = 0;
  // Host time of the first input buffer after the last resume; 0 until it
  // arrives. Its first frame is the take frame the resume returned.
  uint64_t lastResumeFirstInputHostTimeNanos = 0;
  // The take frame count right after the latest kept input buffer, and the
  // host time read when that buffer reached the capture callback. Read
  // together, so both describe the same buffer. Both 0 until the first kept
  // buffer. Input arriving while paused is not kept, so after a resume these
  // still describe the last buffer before the pause until new input arrives.
  uint64_t lastInputBufferEndFrame = 0;
  uint64_t lastInputBufferHostTimeNanos = 0;
};

// How the running take's files are doing.
struct CaptureHealthInfo
{
  // Frames written to the WAV file, overflow silence included. They reach the
  // system with the next flush, up to about a second later.
  uint64_t writtenFrames = 0;
  // Input frames that did not fit in the writer's queue, and the silent
  // frames written in their place so far.
  uint64_t overflowFrames = 0;
  uint64_t silenceFrames = 0;
  // A write, seek or flush of the WAV file failed. Stays set.
  bool writerFailed = false;
  // The mirror file is being written.
  bool mirrorActive = false;
  // The mirror could not be started or a write to it failed: the file will
  // not be kept. Stays set. False without a mirror.
  bool mirrorFailed = false;
};

struct CapturePauseInfo
{
  // Host time (same clock as the clock snapshot) when input stopped being
  // kept. No later input frame is in the take.
  uint64_t pauseHostTimeNanos;
  // Frames the take holds at the pause (the clock snapshot's
  // inputDeviceFrame).
  uint64_t takeFrameCount;
  // Frames written to the WAV file, counted right after its flush. Equal to
  // takeFrameCount unless the flush timed out or the writer failed.
  uint64_t fileFrameCount;
  // Frames handed to the mirror encoder at the same moment; 0 without a
  // working mirror. The encoder still holds its last partial block in memory,
  // and the input after a resume completes it.
  uint64_t mirrorFrameCount;
  uint64_t writerOverflowFrames;
  uint64_t writerSilenceFrames;
  bool writerFailed;
  // Every queued frame reached the WAV file and was flushed.
  bool flushed;
  // The input device was stopped, so the microphone is released.
  bool inputDeviceStopped;
};

struct CaptureResumeInfo
{
  // Host time of the resume call, before the input device started again.
  uint64_t resumeHostTimeNanos;
  // Take frame where the first input after this resume will be written. Equal
  // to the frame count at the pause: nothing is written for the paused time.
  uint64_t resumeFrameIndex;
  // Total paused time so far, this pause included.
  uint64_t pausedNanos;
  // The input device had to be started again (it was stopped at pause).
  bool inputDeviceStarted;
};

struct CaptureLevelInfo
{
  float currentPeak;
  float currentRms;
  float peakSinceLastRead;
  float heldPeak;
  uint64_t frameCount;
};

struct CapturePlaybackStartInfo
{
  unsigned int handle;
  unsigned int sampleRate;
  unsigned int channels;
  uint64_t sessionStartHostTimeNanos;
  uint64_t captureStartHostTimeNanos;
  uint64_t playbackStartHostTimeNanos;
  unsigned int mirrorFormat;
  bool mirrorActive;
};
