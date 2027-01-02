// The fork-only FFI_PLUGIN_EXPORT entry points declared in fork_bindings.h
// (CLAP hosting is in src/clap_bindings.cpp). Moved out of src/bindings.cpp
// unchanged: each reaches the engine only through bindings_internal.h, which
// keeps the admission and lifetime rules it had there.
#include "fork_bindings.h"

#include "bindings_internal.h"
#include "../capture/capture_monitor.h"
#include "../player.h"
#include "../plugin_audio_barrier.h"
#ifdef SOLOUD_ENABLE_CLAP
#include "../clap/clap_host.h"
#endif

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <CoreAudio/CoreAudio.h>
#endif
#endif

// fork: MSVC deprecates the POSIX strdup name (C4996, an error under /WX).
// _strdup also allocates with malloc(), so callers still free() the result.
#if defined(_MSC_VER)
#define fork_strdup _strdup
#else
#define fork_strdup strdup
#endif

namespace
{
  /// Stateless: every use reads bindings.cpp's `player` afresh.
  const soloud_fork::EnginePlayer gPlayer{};

  /// [deviceId], or 0 when that device is gone. When the output in use is
  /// removed, macOS moves the audio unit to the default output by itself, and
  /// miniaudio only reports "stopped" and keeps the old id. The device is no
  /// longer alive by then.
  uint32_t presentOutputDevice(uint32_t deviceId)
  {
#if defined(__APPLE__) && TARGET_OS_OSX
    if (deviceId == 0)
      return 0;
    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, 0};
    UInt32 alive = 0;
    UInt32 size = sizeof(alive);
    if (AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &size,
                                   &alive) != noErr ||
        alive == 0)
      return 0;
#endif
    return deviceId;
  }

  /// Capture devices without a name, or with control characters at its start,
  /// are left out of the lists.
  bool hasReadableName(const char *name)
  {
    for (int i = 0; i < 5 && name[i] != 0; i++)
    {
      if (name[i] < 0x20 && name[i] >= 0)
        return false;
    }
    return name[0] != 0;
  }

#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
  /// Dispose calls these through soloud_fork::onDispose*, inert unless a test
  /// arms them: the first while Player pins are excluded, the second where
  /// it shuts the plugin hosts down after accepting pins again.
  std::atomic<void (*)()> gDisposeUnderLifetimeLockHook{nullptr};
  std::atomic<void (*)()> gDisposePluginShutdownHook{nullptr};

  void soloudTestDisposeUnderLifetimeLock()
  {
    if (auto hook = gDisposeUnderLifetimeLockHook.load(std::memory_order_acquire))
      hook();
  }

  void soloudTestDisposePluginShutdown()
  {
    if (auto hook = gDisposePluginShutdownHook.load(std::memory_order_acquire))
      hook();
  }
#endif
} // namespace

namespace soloud_fork
{
  void onDisposeUnderLifetimeLock()
  {
#ifdef SOLOUD_ENABLE_CLAP
    // Retire-only: CLAP lifecycle calls belong to the main thread, so the
    // teardown is posted there. No mix can reach a retired instance.
    soloud_clap::ClapHostManager::instance().retireAllForDispose();
#endif
#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
    soloudTestDisposeUnderLifetimeLock();
#endif
  }

  void onDisposePluginShutdown()
  {
#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
    soloudTestDisposePluginShutdown();
#endif
  }
} // namespace soloud_fork

#ifdef __cplusplus
extern "C"
{
#endif

  /////////////////////////////////////////
  /// Engine power
  /////////////////////////////////////////

  FFI_PLUGIN_EXPORT bool requestAudioDeviceIdleStop()
  {
    // Never queue a delayed FFI operation: its "idle" observation could be
    // stale by the time it reaches Player. Admission is synchronous and cheap.
    soloud_fork::InitDeinitTryLock guard;
    if (!guard.ownsLock() || !gPlayer)
      return false;
    return gPlayer->requestAudioDeviceIdleStop();
  }

  /////////////////////////////////////////
  /// Native capture (src/capture/)
  /////////////////////////////////////////

  FFI_PLUGIN_EXPORT void listCaptureDevices(char **devicesName, int **deviceId,
                                            int **isDefault, int *n_devices)
  {
    std::vector<CaptureDevice> d = Player::listCaptureDevices();

    int numDevices = 0;
    for (int i = 0; i < (int)d.size(); i++)
    {
      if (!hasReadableName(d[i].name))
      {
        free(d[i].name);
        continue;
      }

      devicesName[numDevices] = fork_strdup(d[i].name);
      isDefault[numDevices] = (int *)malloc(sizeof(int));
      *isDefault[numDevices] = d[i].isDefault;
      deviceId[numDevices] = (int *)malloc(sizeof(int));
      *deviceId[numDevices] = d[i].id;
      free(d[i].name);
      numDevices++;
    }
    *n_devices = numDevices;
  }

  FFI_PLUGIN_EXPORT void freeListCaptureDevices(
      char **devicesName, int **deviceId, int **isDefault, int n_devices)
  {
    for (int i = 0; i < n_devices; i++)
    {
      free(deviceId[i]);
      free(isDefault[i]);
      free(devicesName[i]);
    }
  }

  static PlayerErrors listCaptureDevicesDetailed(
      char **names, unsigned int *ids, unsigned int *isDefault,
      unsigned int *nativeChannels, char **deviceUids,
      unsigned int capacity, unsigned int *count,
      unsigned int *available)
  {
    if (count == nullptr || available == nullptr ||
        (capacity > 0 && (names == nullptr || ids == nullptr ||
                          isDefault == nullptr || nativeChannels == nullptr)))
      return nullPointer;
    // One pointer passed twice, or an array reaching into another, would have
    // the results overwrite each other.
    struct OutputRange
    {
      uintptr_t start;
      uint64_t bytes;
    };
    const OutputRange ranges[] = {
        {reinterpret_cast<uintptr_t>(deviceUids),
         deviceUids ? uint64_t{capacity} * sizeof(*deviceUids) : 0},
        {reinterpret_cast<uintptr_t>(count), sizeof(*count)},
        {reinterpret_cast<uintptr_t>(available), sizeof(*available)},
        {reinterpret_cast<uintptr_t>(names), uint64_t{capacity} * sizeof(*names)},
        {reinterpret_cast<uintptr_t>(ids), uint64_t{capacity} * sizeof(*ids)},
        {reinterpret_cast<uintptr_t>(isDefault),
         uint64_t{capacity} * sizeof(*isDefault)},
        {reinterpret_cast<uintptr_t>(nativeChannels),
         uint64_t{capacity} * sizeof(*nativeChannels)},
    };
    for (const OutputRange &a : ranges)
    {
      for (const OutputRange &b : ranges)
      {
        if (&a != &b && a.bytes > 0 && b.bytes > 0 && a.start <= b.start &&
            b.start - a.start < a.bytes)
          return invalidParameter;
      }
    }
    *count = 0;
    *available = 0;

    std::vector<CaptureDevice> devices;
    try
    {
      devices = Player::listCaptureDevices(true, deviceUids != nullptr);
    }
    catch (...)
    {
      return outOfMemory;
    }
    unsigned int written = 0;
    unsigned int total = 0;
    for (auto &device : devices)
    {
      if (device.name == nullptr || !hasReadableName(device.name))
      {
        free(device.name);
        continue;
      }
      ++total;
      if (written >= capacity)
      {
        free(device.name);
        continue;
      }
      if (deviceUids)
      {
        char *copy = nullptr;
        try
        {
          const std::string uid = captureDeviceUid(device.deviceId);
          copy = static_cast<char *>(malloc(uid.size() + 1));
          if (copy)
            memcpy(copy, uid.c_str(), uid.size() + 1);
        }
        catch (...)
        {
          // Cleanup below also covers a failed string allocation.
        }
        if (!copy)
        {
          freeListCaptureDevicesV3(names, deviceUids, written);
          for (auto *rest = &device; rest != devices.data() + devices.size(); ++rest)
            free(rest->name);
          return outOfMemory;
        }
        deviceUids[written] = copy;
      }
      // The caller owns the name from here on.
      names[written] = device.name;
      ids[written] = device.id;
      isDefault[written] = device.isDefault ? 1 : 0;
      nativeChannels[written] = device.nativeChannels;
      ++written;
    }
    *count = written;
    *available = total;
    return noError;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors listCaptureDevicesV2(
      char **names, unsigned int *ids, unsigned int *isDefault,
      unsigned int *nativeChannels, unsigned int capacity, unsigned int *count,
      unsigned int *available)
  {
    return listCaptureDevicesDetailed(names, ids, isDefault, nativeChannels,
                                      nullptr, capacity, count, available);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors listCaptureDevicesV3(
      char **names, unsigned int *ids, unsigned int *isDefault,
      unsigned int *nativeChannels, char **deviceUids,
      unsigned int capacity, unsigned int *count,
      unsigned int *available)
  {
    if (capacity && !deviceUids)
      return nullPointer;
    return listCaptureDevicesDetailed(names, ids, isDefault, nativeChannels,
                                      deviceUids, capacity, count, available);
  }

  FFI_PLUGIN_EXPORT void freeListCaptureDevicesV3(
      char **names, char **deviceUids, unsigned int count)
  {
    freeListCaptureDevicesV2(names, count);
    freeListCaptureDevicesV2(deviceUids, count);
  }

  FFI_PLUGIN_EXPORT void freeListCaptureDevicesV2(char **names,
                                                  unsigned int count)
  {
    if (names == nullptr)
      return;
    for (unsigned int i = 0; i < count; i++)
    {
      free(names[i]);
      names[i] = nullptr;
    }
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  startCapture(char *path, unsigned int sampleRate, unsigned int channels,
               unsigned int bufferSizeFrames, float inputGainDb,
               int captureDeviceID, char *mirrorPath,
               unsigned int mirrorFormat, unsigned int mirrorBitsPerSample,
               unsigned int *actualSampleRate, unsigned int *actualChannels,
               uint64_t *sessionStartHostTimeNanos,
               uint64_t *captureStartHostTimeNanos,
               unsigned int *actualMirrorFormat, unsigned int *mirrorActive)
  {
    if (!gPlayer)
      return backendNotInited;
    if (path == nullptr || actualSampleRate == nullptr ||
        actualChannels == nullptr || sessionStartHostTimeNanos == nullptr ||
        captureStartHostTimeNanos == nullptr || actualMirrorFormat == nullptr ||
        mirrorActive == nullptr)
      return nullPointer;

    CaptureFormat format;
    format.mirrorFormat = mirrorFormat;
    format.mirrorBitsPerSample = mirrorBitsPerSample;
    CaptureStartInfo info;
    PlayerErrors result = gPlayer->startCapture(
        std::string(path), sampleRate, channels, bufferSizeFrames, inputGainDb,
        captureDeviceID,
        mirrorPath == nullptr ? std::string() : std::string(mirrorPath),
        format, &info);
    if (result == noError)
    {
      *actualSampleRate = info.sampleRate;
      *actualChannels = info.channels;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      *actualMirrorFormat = info.mirrorFormat;
      *mirrorActive = info.mirrorActive ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureAndPlay(
      char *path, unsigned int soundHash, unsigned int busId,
      unsigned int sampleRate, unsigned int channels,
      unsigned int bufferSizeFrames, float volume, float pan,
      double startAtSeconds, bool looping, double loopingStartAt,
      float inputGainDb, int captureDeviceID, char *mirrorPath,
      unsigned int mirrorFormat, unsigned int mirrorBitsPerSample,
      unsigned int *handle, unsigned int *actualSampleRate,
      unsigned int *actualChannels, uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      uint64_t *playbackStartHostTimeNanos, unsigned int *actualMirrorFormat,
      unsigned int *mirrorActive)
  {
    if (!gPlayer)
      return backendNotInited;
    if (path == nullptr || handle == nullptr || actualSampleRate == nullptr ||
        actualChannels == nullptr || sessionStartHostTimeNanos == nullptr ||
        captureStartHostTimeNanos == nullptr ||
        playbackStartHostTimeNanos == nullptr ||
        actualMirrorFormat == nullptr || mirrorActive == nullptr)
      return nullPointer;

    CaptureFormat format;
    format.mirrorFormat = mirrorFormat;
    format.mirrorBitsPerSample = mirrorBitsPerSample;
    CapturePlaybackStartInfo info;
    PlayerErrors result = gPlayer->startCaptureAndPlay(
        std::string(path), soundHash, busId, sampleRate, channels,
        bufferSizeFrames, volume, pan, startAtSeconds, looping, loopingStartAt,
        inputGainDb, captureDeviceID,
        mirrorPath == nullptr ? std::string() : std::string(mirrorPath),
        format, &info);
    if (result == noError)
    {
      *handle = info.handle;
      *actualSampleRate = info.sampleRate;
      *actualChannels = info.channels;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      *playbackStartHostTimeNanos = info.playbackStartHostTimeNanos;
      *actualMirrorFormat = info.mirrorFormat;
      *mirrorActive = info.mirrorActive ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  startCaptureV2(char *path, unsigned int sampleRate, unsigned int channels,
                 unsigned int bufferSizeFrames, float inputGainDb,
                 int captureDeviceID, unsigned int wavBitsPerSample,
                 char *mirrorPath, unsigned int mirrorFormat,
                 unsigned int mirrorBitsPerSample, unsigned int mirrorBitrate,
                 unsigned int *actualSampleRate, unsigned int *actualChannels,
                 uint64_t *sessionStartHostTimeNanos,
                 uint64_t *captureStartHostTimeNanos,
                 unsigned int *actualMirrorFormat, unsigned int *mirrorActive)
  {
    return startCaptureV3(
        path, sampleRate, channels, bufferSizeFrames, inputGainDb,
        captureDeviceID, -1, nullptr, wavBitsPerSample, mirrorPath,
        mirrorFormat, mirrorBitsPerSample, mirrorBitrate, actualSampleRate,
        actualChannels, sessionStartHostTimeNanos, captureStartHostTimeNanos,
        actualMirrorFormat, mirrorActive);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  startCaptureV3(char *path, unsigned int sampleRate, unsigned int channels,
                 unsigned int bufferSizeFrames, float inputGainDb,
                 int captureDeviceID, int inputChannelOffset,
                 const char *expectedDeviceUid, unsigned int wavBitsPerSample,
                 char *mirrorPath, unsigned int mirrorFormat,
                 unsigned int mirrorBitsPerSample, unsigned int mirrorBitrate,
                 unsigned int *actualSampleRate, unsigned int *actualChannels,
                 uint64_t *sessionStartHostTimeNanos,
                 uint64_t *captureStartHostTimeNanos,
                 unsigned int *actualMirrorFormat, unsigned int *mirrorActive)
  {
    if (!gPlayer)
      return backendNotInited;
    if (path == nullptr || actualSampleRate == nullptr ||
        actualChannels == nullptr || sessionStartHostTimeNanos == nullptr ||
        captureStartHostTimeNanos == nullptr || actualMirrorFormat == nullptr ||
        mirrorActive == nullptr)
      return nullPointer;
    if (!std::isfinite(inputGainDb))
      return invalidParameter;

    CaptureFormat format;
    format.strict = true;
    format.inputChannelOffset = inputChannelOffset;
    format.expectedDeviceUid = expectedDeviceUid;
    format.wavBitsPerSample = wavBitsPerSample;
    format.mirrorBitrate = mirrorBitrate;
    format.mirrorFormat = mirrorFormat;
    format.mirrorBitsPerSample = mirrorBitsPerSample;
    CaptureStartInfo info;
    PlayerErrors result = outOfMemory;
    try
    {
      result = gPlayer->startCapture(
          std::string(path), sampleRate, channels, bufferSizeFrames, inputGainDb,
          captureDeviceID,
          mirrorPath == nullptr ? std::string() : std::string(mirrorPath),
          format, &info);
    }
    catch (...)
    {
      return outOfMemory;
    }
    if (result == noError)
    {
      *actualSampleRate = info.sampleRate;
      *actualChannels = info.channels;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      *actualMirrorFormat = info.mirrorFormat;
      *mirrorActive = info.mirrorActive ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureAndPlayV2(
      char *path, unsigned int soundHash, unsigned int busId,
      unsigned int sampleRate, unsigned int channels,
      unsigned int bufferSizeFrames, float volume, float pan,
      double startAtSeconds, bool looping, double loopingStartAt,
      float inputGainDb, int captureDeviceID, unsigned int wavBitsPerSample,
      char *mirrorPath, unsigned int mirrorFormat,
      unsigned int mirrorBitsPerSample, unsigned int mirrorBitrate,
      unsigned int *handle, unsigned int *actualSampleRate,
      unsigned int *actualChannels, uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      uint64_t *playbackStartHostTimeNanos, unsigned int *actualMirrorFormat,
      unsigned int *mirrorActive)
  {
    return startCaptureAndPlayV3(
        path, soundHash, busId, sampleRate, channels, bufferSizeFrames,
        volume, pan, startAtSeconds, looping, loopingStartAt, inputGainDb,
        captureDeviceID, -1, nullptr, wavBitsPerSample, mirrorPath,
        mirrorFormat, mirrorBitsPerSample, mirrorBitrate, handle,
        actualSampleRate, actualChannels, sessionStartHostTimeNanos,
        captureStartHostTimeNanos, playbackStartHostTimeNanos,
        actualMirrorFormat, mirrorActive);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureAndPlayV3(
      char *path, unsigned int soundHash, unsigned int busId,
      unsigned int sampleRate, unsigned int channels,
      unsigned int bufferSizeFrames, float volume, float pan,
      double startAtSeconds, bool looping, double loopingStartAt,
      float inputGainDb, int captureDeviceID, int inputChannelOffset,
      const char *expectedDeviceUid, unsigned int wavBitsPerSample,
      char *mirrorPath, unsigned int mirrorFormat,
      unsigned int mirrorBitsPerSample, unsigned int mirrorBitrate,
      unsigned int *handle, unsigned int *actualSampleRate,
      unsigned int *actualChannels, uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      uint64_t *playbackStartHostTimeNanos, unsigned int *actualMirrorFormat,
      unsigned int *mirrorActive)
  {
    if (!gPlayer)
      return backendNotInited;
    if (path == nullptr || handle == nullptr || actualSampleRate == nullptr ||
        actualChannels == nullptr || sessionStartHostTimeNanos == nullptr ||
        captureStartHostTimeNanos == nullptr ||
        playbackStartHostTimeNanos == nullptr ||
        actualMirrorFormat == nullptr || mirrorActive == nullptr)
      return nullPointer;
    if (!std::isfinite(volume) || !std::isfinite(pan) ||
        !std::isfinite(startAtSeconds) || !std::isfinite(loopingStartAt) ||
        !std::isfinite(inputGainDb))
      return invalidParameter;

    CaptureFormat format;
    format.strict = true;
    format.inputChannelOffset = inputChannelOffset;
    format.expectedDeviceUid = expectedDeviceUid;
    format.wavBitsPerSample = wavBitsPerSample;
    format.mirrorBitrate = mirrorBitrate;
    format.mirrorFormat = mirrorFormat;
    format.mirrorBitsPerSample = mirrorBitsPerSample;
    CapturePlaybackStartInfo info;
    PlayerErrors result = outOfMemory;
    try
    {
      result = gPlayer->startCaptureAndPlay(
          std::string(path), soundHash, busId, sampleRate, channels,
          bufferSizeFrames, volume, pan, startAtSeconds, looping, loopingStartAt,
          inputGainDb, captureDeviceID,
          mirrorPath == nullptr ? std::string() : std::string(mirrorPath),
          format, &info);
    }
    catch (...)
    {
      return outOfMemory;
    }
    if (result == noError)
    {
      *handle = info.handle;
      *actualSampleRate = info.sampleRate;
      *actualChannels = info.channels;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      *playbackStartHostTimeNanos = info.playbackStartHostTimeNanos;
      *actualMirrorFormat = info.mirrorFormat;
      *mirrorActive = info.mirrorActive ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureListenV3(
      unsigned int sampleRate, unsigned int channels, unsigned int bufferSizeFrames,
      float inputGainDb, int captureDeviceID, int inputChannelOffset,
      const char *expectedDeviceUid, unsigned int *actualSampleRate,
      unsigned int *actualChannels, uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos)
  {
    if (!gPlayer)
      return backendNotInited;
    if (!actualSampleRate || !actualChannels || !sessionStartHostTimeNanos ||
        !captureStartHostTimeNanos)
      return nullPointer;
    CaptureFormat format;
    format.strict = true;
    format.listenOnly = true;
    format.inputChannelOffset = inputChannelOffset;
    format.expectedDeviceUid = expectedDeviceUid;
    CaptureStartInfo info;
    try
    {
      const auto result = gPlayer->startCapture(
          {}, sampleRate, channels, bufferSizeFrames, inputGainDb,
          captureDeviceID, {}, format, &info);
      if (result != noError)
        return result;
      *actualSampleRate = info.sampleRate;
      *actualChannels = info.channels;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      return noError;
    }
    catch (...)
    {
      return outOfMemory;
    }
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  stopCapture(unsigned int *sampleRate, unsigned int *channels,
              uint64_t *frameCount, uint64_t *sessionStartHostTimeNanos,
              uint64_t *captureStartHostTimeNanos,
              uint64_t *firstInputBufferHostTimeNanos,
              uint64_t *firstInputBufferFrameIndex,
              uint64_t *captureStopHostTimeNanos, unsigned int *mirrorFormat,
              unsigned int *mirrorSucceeded, uint64_t *mirrorFrameCount,
              uint64_t *writerOverflowFrames, uint64_t *writerSilenceFrames,
              unsigned int *writerFailed)
  {
    if (!gPlayer)
      return backendNotInited;
    if (sampleRate == nullptr || channels == nullptr || frameCount == nullptr ||
        sessionStartHostTimeNanos == nullptr ||
        captureStartHostTimeNanos == nullptr ||
        firstInputBufferHostTimeNanos == nullptr ||
        firstInputBufferFrameIndex == nullptr ||
        captureStopHostTimeNanos == nullptr || mirrorFormat == nullptr ||
        mirrorSucceeded == nullptr || mirrorFrameCount == nullptr ||
        writerOverflowFrames == nullptr || writerSilenceFrames == nullptr ||
        writerFailed == nullptr)
      return nullPointer;

    CaptureStopInfo info;
    PlayerErrors result = gPlayer->stopCapture(&info);
    if (result == noError)
    {
      *sampleRate = info.sampleRate;
      *channels = info.channels;
      *frameCount = info.frameCount;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *captureStartHostTimeNanos = info.captureStartHostTimeNanos;
      *firstInputBufferHostTimeNanos = info.firstInputBufferHostTimeNanos;
      *firstInputBufferFrameIndex = info.firstInputBufferFrameIndex;
      *captureStopHostTimeNanos = info.captureStopHostTimeNanos;
      *mirrorFormat = info.mirrorFormat;
      *mirrorSucceeded = info.mirrorSucceeded ? 1 : 0;
      *mirrorFrameCount = info.mirrorFrameCount;
      *writerOverflowFrames = info.writerOverflowFrames;
      *writerSilenceFrames = info.writerSilenceFrames;
      *writerFailed = info.writerFailed ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors cancelCapture()
  {
    if (!gPlayer)
      return backendNotInited;
    return gPlayer->cancelCapture();
  }

  FFI_PLUGIN_EXPORT int isCaptureRecording()
  {
    if (!gPlayer)
      return 0;
    return gPlayer->isCaptureRecording() ? 1 : 0;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureClockSnapshot(uint64_t *hostTimeNanos,
                          uint64_t *sessionStartHostTimeNanos,
                          unsigned int *sampleRate,
                          uint64_t *inputDeviceFrame)
  {
    if (!gPlayer)
      return backendNotInited;
    if (hostTimeNanos == nullptr || sessionStartHostTimeNanos == nullptr ||
        sampleRate == nullptr || inputDeviceFrame == nullptr)
      return nullPointer;

    CaptureClockInfo info;
    PlayerErrors result = gPlayer->getCaptureClockSnapshot(&info);
    if (result == noError)
    {
      *hostTimeNanos = info.hostTimeNanos;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *sampleRate = info.sampleRate;
      *inputDeviceFrame = info.inputDeviceFrame;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureLevelSnapshot(
      float *currentPeak, float *currentRms, float *peakSinceLastRead,
      float *heldPeak, uint64_t *frameCount)
  {
    if (!gPlayer)
      return backendNotInited;
    if (currentPeak == nullptr || currentRms == nullptr ||
        peakSinceLastRead == nullptr || heldPeak == nullptr ||
        frameCount == nullptr)
      return nullPointer;

    CaptureLevelInfo info;
    PlayerErrors result = gPlayer->getCaptureLevelSnapshot(&info);
    if (result == noError)
    {
      *currentPeak = info.currentPeak;
      *currentRms = info.currentRms;
      *peakSinceLastRead = info.peakSinceLastRead;
      *heldPeak = info.heldPeak;
      *frameCount = info.frameCount;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureInputLatency(double *seconds)
  {
    if (!gPlayer)
      return backendNotInited;
    if (seconds == nullptr)
      return nullPointer;
    *seconds = gPlayer->getCaptureInputLatency();
    return noError;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureClockSnapshotWithPause(
      uint64_t *hostTimeNanos, uint64_t *sessionStartHostTimeNanos,
      unsigned int *sampleRate, uint64_t *inputDeviceFrame,
      unsigned int *paused, uint64_t *pausedNanos, unsigned int *pauseCount,
      uint64_t *lastPauseHostTimeNanos, uint64_t *lastResumeHostTimeNanos,
      uint64_t *lastResumeFirstInputHostTimeNanos,
      uint64_t *lastInputBufferEndFrame,
      uint64_t *lastInputBufferHostTimeNanos)
  {
    if (!gPlayer)
      return backendNotInited;
    if (hostTimeNanos == nullptr || sessionStartHostTimeNanos == nullptr ||
        sampleRate == nullptr || inputDeviceFrame == nullptr ||
        paused == nullptr || pausedNanos == nullptr ||
        pauseCount == nullptr || lastPauseHostTimeNanos == nullptr ||
        lastResumeHostTimeNanos == nullptr ||
        lastResumeFirstInputHostTimeNanos == nullptr ||
        lastInputBufferEndFrame == nullptr ||
        lastInputBufferHostTimeNanos == nullptr)
      return nullPointer;

    CaptureClockInfo info;
    PlayerErrors result = gPlayer->getCaptureClockSnapshot(&info);
    if (result == noError)
    {
      *hostTimeNanos = info.hostTimeNanos;
      *sessionStartHostTimeNanos = info.sessionStartHostTimeNanos;
      *sampleRate = info.sampleRate;
      *inputDeviceFrame = info.inputDeviceFrame;
      *paused = info.paused ? 1 : 0;
      *pausedNanos = info.pausedNanos;
      *pauseCount = info.pauseCount;
      *lastPauseHostTimeNanos = info.lastPauseHostTimeNanos;
      *lastResumeHostTimeNanos = info.lastResumeHostTimeNanos;
      *lastResumeFirstInputHostTimeNanos =
          info.lastResumeFirstInputHostTimeNanos;
      *lastInputBufferEndFrame = info.lastInputBufferEndFrame;
      *lastInputBufferHostTimeNanos = info.lastInputBufferHostTimeNanos;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureMonitorState(uint64_t *routeGeneration, unsigned int *enabled,
                         float *volume, uint32_t *outputDeviceId)
  {
    if (routeGeneration == nullptr || enabled == nullptr ||
        volume == nullptr || outputDeviceId == nullptr)
      return nullPointer;
    const CaptureMonitor::State state = CaptureMonitor::state();
    *routeGeneration = state.generation;
    *enabled = state.enabled ? 1 : 0;
    *volume = state.volume;
    *outputDeviceId = presentOutputDevice(state.outputDeviceId);
    return noError;
  }

  // Called while the system reports a route change, on its thread: no player,
  // no lock.
  FFI_PLUGIN_EXPORT uint64_t revokeCaptureMonitor()
  {
    return CaptureMonitor::revoke();
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  setCaptureMonitor(unsigned int enabled, float volume,
                    uint64_t expectedGeneration)
  {
    // Turns it off whatever the volume is.
    if (enabled == 0)
      return CaptureMonitor::disable(volume) ? noError : invalidParameter;
    if (!CaptureMonitor::isValidVolume(volume))
      return invalidParameter;

    struct Request
    {
      float volume;
      uint64_t generation;
    } request{volume, expectedGeneration};
    return soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        {
          // The take first. One that ends after this look revokes, and then
          // the generation no longer matches.
          const PlayerErrors running = pinned.isCaptureRunningForMonitor();
          if (running != noError)
            return running;
          const Request &wanted = *static_cast<const Request *>(context);
          switch (CaptureMonitor::enable(wanted.volume, wanted.generation))
          {
          case CaptureMonitor::Allowed::yes:
            return noError;
          case CaptureMonitor::Allowed::unknownOutput:
            return notImplemented;
          case CaptureMonitor::Allowed::unsupportedFormat:
            return audioFormatNotSupported;
          case CaptureMonitor::Allowed::over:
            break;
          }
          return invalidParameter;
        },
        &request);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureHealth(uint64_t *writtenFrames, uint64_t *overflowFrames,
                   uint64_t *silenceFrames, unsigned int *writerFailed,
                   unsigned int *mirrorActive, unsigned int *mirrorFailed)
  {
    if (writtenFrames == nullptr || overflowFrames == nullptr ||
        silenceFrames == nullptr || writerFailed == nullptr ||
        mirrorActive == nullptr || mirrorFailed == nullptr)
      return nullPointer;

    // Polled from any thread, so the player is pinned: a dispose() meanwhile
    // waits for this call, which never waits itself.
    CaptureHealthInfo info;
    const PlayerErrors result = soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        {
          return pinned.getCaptureHealth(
              static_cast<CaptureHealthInfo *>(context));
        },
        &info);
    if (result == noError)
    {
      *writtenFrames = info.writtenFrames;
      *overflowFrames = info.overflowFrames;
      *silenceFrames = info.silenceFrames;
      *writerFailed = info.writerFailed ? 1 : 0;
      *mirrorActive = info.mirrorActive ? 1 : 0;
      *mirrorFailed = info.mirrorFailed ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum CaptureControlResult
  pauseCapture(uint64_t *pauseHostTimeNanos, uint64_t *takeFrameCount,
               uint64_t *fileFrameCount, uint64_t *mirrorFrameCount,
               uint64_t *writerOverflowFrames, uint64_t *writerSilenceFrames,
               unsigned int *writerFailed, unsigned int *flushed,
               unsigned int *inputDeviceStopped)
  {
    if (!gPlayer)
      return captureControlBackendNotInitialized;
    if (pauseHostTimeNanos == nullptr || takeFrameCount == nullptr ||
        fileFrameCount == nullptr || mirrorFrameCount == nullptr ||
        writerOverflowFrames == nullptr || writerSilenceFrames == nullptr ||
        writerFailed == nullptr || flushed == nullptr ||
        inputDeviceStopped == nullptr)
      return captureControlNullPointer;

    CapturePauseInfo info{};
    const CaptureControlResult result = gPlayer->pauseCapture(&info);
    if (result == captureControlOk)
    {
      *pauseHostTimeNanos = info.pauseHostTimeNanos;
      *takeFrameCount = info.takeFrameCount;
      *fileFrameCount = info.fileFrameCount;
      *mirrorFrameCount = info.mirrorFrameCount;
      *writerOverflowFrames = info.writerOverflowFrames;
      *writerSilenceFrames = info.writerSilenceFrames;
      *writerFailed = info.writerFailed ? 1 : 0;
      *flushed = info.flushed ? 1 : 0;
      *inputDeviceStopped = info.inputDeviceStopped ? 1 : 0;
    }
    return result;
  }

  FFI_PLUGIN_EXPORT enum CaptureControlResult
  resumeCapture(uint64_t *resumeHostTimeNanos, uint64_t *resumeFrameIndex,
                uint64_t *pausedNanos, unsigned int *inputDeviceStarted)
  {
    if (!gPlayer)
      return captureControlBackendNotInitialized;
    if (resumeHostTimeNanos == nullptr || resumeFrameIndex == nullptr ||
        pausedNanos == nullptr || inputDeviceStarted == nullptr)
      return captureControlNullPointer;

    CaptureResumeInfo info{};
    const CaptureControlResult result = gPlayer->resumeCapture(&info);
    if (result == captureControlOk)
    {
      *resumeHostTimeNanos = info.resumeHostTimeNanos;
      *resumeFrameIndex = info.resumeFrameIndex;
      *pausedNanos = info.pausedNanos;
      *inputDeviceStarted = info.inputDeviceStarted ? 1 : 0;
    }
    return result;
  }

  /////////////////////////////////////////
  /// Voice groups
  /////////////////////////////////////////

  FFI_PLUGIN_EXPORT enum VoiceGroupStartResult scheduleVoiceGroupStartAt(
      unsigned int voiceGroupHandle, unsigned int requiredMainHandle,
      int expectedMemberCount, double engineDeadline)
  {
    if (!gPlayer || !gPlayer->isInited())
      return voiceGroupStartBackendNotInitialized;
    return gPlayer->scheduleVoiceGroupStartAt(
        voiceGroupHandle, requiredMainHandle, expectedMemberCount,
        engineDeadline);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors handoffVoiceGroups(
      const unsigned int *outgoing, int outgoingCount,
      const unsigned int *incoming, int incomingCount, double fadeSeconds)
  {
    if (outgoing == nullptr || incoming == nullptr)
      return nullPointer;
    if (outgoingCount <= 0 || incomingCount <= 0)
      return invalidParameter;
    auto handoff = [&](Player &pinned)
    {
      return pinned.handoffVoiceGroups(
          outgoing, static_cast<unsigned int>(outgoingCount), incoming,
          static_cast<unsigned int>(incomingCount), fadeSeconds);
    };
    return soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        { return (*static_cast<decltype(handoff) *>(context))(pinned); },
        &handoff);
  }

  /////////////////////////////////////////
  /// Playback anchors
  /////////////////////////////////////////

  FFI_PLUGIN_EXPORT enum PlayerErrors getPlaybackAnchors(
      const unsigned int *handles, int count, double *outEngineTime,
      double *outValues, int *outStates)
  {
    if (!gPlayer || !gPlayer->isInited())
      return backendNotInited;
    if (handles == nullptr || outEngineTime == nullptr ||
        outValues == nullptr || outStates == nullptr)
      return nullPointer;
    if (count <= 0 ||
        count > static_cast<int>(SoLoud::PLAYBACK_ANCHOR_MAX_HANDLES))
      return invalidParameter;
    try
    {
      return gPlayer->getPlaybackAnchors(handles,
                                         static_cast<unsigned int>(count),
                                         outEngineTime, outValues, outStates);
    }
    catch (...)
    {
      return unknownError;
    }
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors seekPrecise(unsigned int handle,
                                                  double seconds)
  {
    if (!gPlayer || !gPlayer->isInited())
      return backendNotInited;
    try
    {
      return gPlayer->seekPrecise(handle, seconds);
    }
    catch (const std::bad_alloc &)
    {
      return outOfMemory;
    }
    catch (...)
    {
      return unknownError;
    }
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors seekFrame(unsigned int handle, uint64_t frame)
  {
    auto seek = [handle, frame](Player &player)
    { return player.seekFrame(handle, frame); };
    return soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        { return (*static_cast<decltype(seek) *>(context))(pinned); },
        &seek);
  }

  /////////////////////////////////////////
  /// Voice envelope
  /////////////////////////////////////////

  FFI_PLUGIN_EXPORT enum PlayerErrors setVoiceEnvelope(
      unsigned int handle, float clipGain, int64_t fadeInStart,
      int64_t fadeInLength, int32_t fadeInCurve, int64_t fadeOutStart,
      int64_t fadeOutLength, int32_t fadeOutCurve, int64_t boundaryInLength,
      int64_t boundaryOutStart, int64_t boundaryOutLength)
  {
    SoLoud::VoiceEnvelope envelope;
    envelope.mClipGain = clipGain;
    envelope.mFadeInStart = fadeInStart;
    envelope.mFadeInLength = fadeInLength;
    envelope.mFadeInCurve = fadeInCurve;
    envelope.mFadeOutStart = fadeOutStart;
    envelope.mFadeOutLength = fadeOutLength;
    envelope.mFadeOutCurve = fadeOutCurve;
    envelope.mBoundaryInLength = boundaryInLength;
    envelope.mBoundaryOutStart = boundaryOutStart;
    envelope.mBoundaryOutLength = boundaryOutLength;
    auto install = [&](Player &pinned)
    { return pinned.setVoiceEnvelope(handle, envelope); };
    return soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        { return (*static_cast<decltype(install) *>(context))(pinned); },
        &install);
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors clearVoiceEnvelope(unsigned int handle)
  {
    return soloud_fork::withPlayerOperation(
        [](Player &pinned, void *context)
        { return pinned.clearVoiceEnvelope(*static_cast<unsigned int *>(context)); },
        &handle);
  }

#ifndef __EMSCRIPTEN__
  FFI_PLUGIN_EXPORT enum PlayerErrors setLoopGap(unsigned int handle,
                                                 double seconds)
  {
    if (!gPlayer || !gPlayer->isInited())
      return backendNotInited;
    try
    {
      return gPlayer->setLoopGap(handle, seconds);
    }
    catch (const std::bad_alloc &)
    {
      return outOfMemory;
    }
    catch (...)
    {
      return unknownError;
    }
  }
#endif // __EMSCRIPTEN__

  /////////////////////////////////////////
  /// Loaded-source loudness
  /////////////////////////////////////////
  //
  // Both exports pin the Player with InitDeinitTryLock rather than a
  // PlayerLease. Every write of `player` holds init_deinit_mutex: initEngine()
  // replaces it under that lock, and dispose() destroys and recreates it in
  // disposeLocked(), which runs under it too. So a held try-lock keeps the
  // Player alive for the whole call, and a failed one returns busy at once
  // instead of waiting behind an init or a teardown the way PlayerLease's
  // shared lock would. A disposeSound() export also takes init_deinit_mutex,
  // so it cannot run inside one measurement step; the step re-checks the
  // sound's serial and stream generation on every copy for the changes that
  // can (resetBufferStream(), and sound changes under sounds_mutex).

  FFI_PLUGIN_EXPORT enum LoadedSourceLoudnessStatus getLoadedSourcePcmInfo(
      unsigned int soundHash, unsigned int *serialHi, unsigned int *serialLo,
      unsigned int *generationHi, unsigned int *generationLo,
      unsigned int *sampleRate, unsigned int *channels,
      unsigned int *frameCount)
  {
    unsigned int *outputs[] = {serialHi, serialLo, generationHi, generationLo,
                               sampleRate, channels, frameCount};
    for (unsigned int *out : outputs)
    {
      if (out == nullptr)
        return loadedSourceLoudnessInvalidArgument;
    }
    for (unsigned int *out : outputs)
      *out = 0;
    try
    {
      // Nonblocking admission: no init or dispose can start while it holds.
      soloud_fork::InitDeinitTryLock guard;
      if (!guard.ownsLock())
        return loadedSourceLoudnessBusy;
      if (!gPlayer)
        return loadedSourceLoudnessUnsupported;
      uint64_t serial = 0;
      uint64_t generation = 0;
      unsigned int rate = 0;
      unsigned int count = 0;
      unsigned int frames = 0;
      const LoadedSourceLoudnessStatus status = gPlayer->getLoadedSourcePcmInfo(
          soundHash, serial, generation, rate, count, frames);
      if (status != loadedSourceLoudnessOk)
        return status;
      *serialHi = static_cast<unsigned int>(serial >> 32);
      *serialLo = static_cast<unsigned int>(serial & 0xffffffffu);
      *generationHi = static_cast<unsigned int>(generation >> 32);
      *generationLo = static_cast<unsigned int>(generation & 0xffffffffu);
      *sampleRate = rate;
      *channels = count;
      *frameCount = frames;
      return loadedSourceLoudnessOk;
    }
    catch (...)
    {
      return loadedSourceLoudnessBusy;
    }
  }

  FFI_PLUGIN_EXPORT enum LoadedSourceLoudnessStatus measureLoadedSourceLoudness(
      unsigned int soundHash, unsigned int serialHi, unsigned int serialLo,
      unsigned int generationHi, unsigned int generationLo,
      unsigned int startFrame, unsigned int frameCount, unsigned int binFrames,
      double *filterState, double *outPowers, unsigned int maxPowers,
      unsigned int *powersWritten)
  {
    if (powersWritten == nullptr)
      return loadedSourceLoudnessInvalidArgument;
    *powersWritten = 0;
    try
    {
      soloud_fork::InitDeinitTryLock guard;
      if (!guard.ownsLock())
        return loadedSourceLoudnessBusy;
      if (!gPlayer)
        return loadedSourceLoudnessUnsupported;
      const uint64_t serial =
          (static_cast<uint64_t>(serialHi) << 32) | serialLo;
      const uint64_t generation =
          (static_cast<uint64_t>(generationHi) << 32) | generationLo;
      unsigned int written = 0;
      const LoadedSourceLoudnessStatus status =
          gPlayer->measureLoadedSourceLoudness(
              soundHash, serial, generation, startFrame, frameCount, binFrames,
              filterState, outPowers, maxPowers, written);
      if (status == loadedSourceLoudnessOk)
        *powersWritten = written;
      return status;
    }
    catch (...)
    {
      // bad_alloc of the copy buffer: nothing was written; try again later.
      return loadedSourceLoudnessBusy;
    }
  }

  /////////////////////////////////////////
  /// Plugin audio barrier (plugin_audio_barrier.h)
  /////////////////////////////////////////

#if defined(SOLOUD_ENABLE_VST3) || defined(SOLOUD_ENABLE_CLAP)
  /// Audio-thread barrier for plugin unloading (VST3 and CLAP): returns once
  /// no mix that may have loaded a plugin pointer from a lookup table is
  /// still running. Pins the Player only for the barrier itself,
  /// never across plugin shutdown (which can close editor windows).
  ///
  /// Deliberately not a PlayerLease: a lease gives up while a teardown is
  /// pending, and a barrier must never give up -- the device may still be
  /// mixing until the teardown actually stops it. Waiting for the pin
  /// guarantees one of two outcomes: either this runs before
  /// the teardown and synchronizes with the live mixer, or it waits for the
  /// teardown to finish, by which point the device is stopped and the new
  /// Player is not initialized, so nothing is mixing.
  void soloud_pluginAudioThreadBarrier(void * /*userData*/)
  {
    soloud_fork::withPlayerLifetimePin([](Player *p) {
      if (p != nullptr && p->isInited())
      {
        // Mixing and the post-ring filters each run under their own lock.
        p->soloud.audioThreadBarrier_internal();
      }
    });
  }
#endif

#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
  /////////////////////////////////////////
  /// Test hooks
  /////////////////////////////////////////

  /// Arms (or, with nulls, disarms) the two dispose hooks above.
  FFI_PLUGIN_EXPORT void soloudTestSetDisposeHooks(void (*underLifetimeLock)(),
                                                   void (*pluginShutdown)())
  {
    gDisposeUnderLifetimeLockHook.store(underLifetimeLock,
                                        std::memory_order_release);
    gDisposePluginShutdownHook.store(pluginShutdown, std::memory_order_release);
  }
#endif

#ifdef __cplusplus
}
#endif
