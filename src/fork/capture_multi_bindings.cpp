// Flat V4 arrays stay at the ABI boundary. Check every output before a
// session operation can stop input, consume a meter or withdraw health.
#include "fork_bindings.h"
#include "bindings_internal.h"
#include "../player.h"

#include <initializer_list>

namespace
{
  const soloud_fork::EnginePlayer gPlayer{};

  struct CaptureOutputSpan
  {
    uintptr_t address;
    uint64_t bytes;
  };

  template<class T>
  CaptureOutputSpan outputSpan(T *ptr, unsigned count = 1)
  {
    return {reinterpret_cast<uintptr_t>(ptr), uint64_t(count) * sizeof(T)};
  }

  bool distinctCaptureOutputs(std::initializer_list<CaptureOutputSpan> spans)
  {
    for (auto a = spans.begin(); a != spans.end(); ++a)
    {
      if (a->bytes > UINTPTR_MAX - a->address)
        return false;
      for (auto b = spans.begin(); b != a; ++b)
        if (a->address < b->address + b->bytes && b->address < a->address + a->bytes)
          return false;
    }
    return true;
  }
}

extern "C"
{
  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureMultiV4(
      unsigned int sampleRate,
      unsigned int bufferSizeFrames,
      int captureDeviceID,
      const char *expectedDeviceUid,
      unsigned int wavBitsPerSample,
      unsigned int mirrorFormat,
      unsigned int mirrorBitsPerSample,
      unsigned int mirrorBitrate,
      unsigned int laneCount,
      const char *const *paths,
      const char *const *mirrorPaths,
      const unsigned int *channels,
      const int *inputChannelOffsets,
      const float *inputGainDbs,
      unsigned int *actualSampleRate,
      uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      unsigned int *actualChannels,
      unsigned int *actualMirrorFormats,
      unsigned int *mirrorActives)
  try
  {
    if (!gPlayer)
      return backendNotInited;
    if (!laneCount || laneCount > kStudioMaxCaptureLanes)
      return invalidParameter;
    if (!paths ||
        !channels ||
        !inputChannelOffsets ||
        !inputGainDbs ||
        !actualSampleRate ||
        !sessionStartHostTimeNanos ||
        !captureStartHostTimeNanos ||
        !actualChannels ||
        !actualMirrorFormats ||
        !mirrorActives)
      return nullPointer;
    if (mirrorFormat && !mirrorPaths)
      return nullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(actualSampleRate),
        outputSpan(sessionStartHostTimeNanos),
        outputSpan(captureStartHostTimeNanos),
        outputSpan(actualChannels, laneCount),
        outputSpan(actualMirrorFormats, laneCount),
        outputSpan(mirrorActives, laneCount)}))
      return invalidParameter;
    CaptureFormat format;
    format.expectedDeviceUid = expectedDeviceUid;
    format.wavBitsPerSample = wavBitsPerSample;
    format.mirrorFormat = mirrorFormat;
    format.mirrorBitsPerSample = mirrorBitsPerSample;
    format.mirrorBitrate = mirrorBitrate;
    CaptureLaneConfig lanes[kStudioMaxCaptureLanes];
    for (unsigned i = 0; i < laneCount; ++i)
    {
      if (!paths[i] || (mirrorFormat && !mirrorPaths[i]))
        return nullPointer;
      lanes[i].path = paths[i];
      if (mirrorPaths && mirrorPaths[i])
        lanes[i].mirrorPath = mirrorPaths[i];
      lanes[i].channels = channels[i];
      lanes[i].offset = inputChannelOffsets[i];
      lanes[i].gainDb = inputGainDbs[i];
    }
    CaptureStartInfo info[kStudioMaxCaptureLanes]{};
    const auto result = gPlayer->startMulti(lanes, laneCount, sampleRate, bufferSizeFrames,
                                             captureDeviceID, format, info);
    if (result != noError)
      return result;
    *actualSampleRate = info[0].sampleRate;
    *sessionStartHostTimeNanos = info[0].sessionStartHostTimeNanos;
    *captureStartHostTimeNanos = info[0].captureStartHostTimeNanos;
    for (unsigned i = 0; i < laneCount; ++i)
    {
      actualChannels[i] = info[i].channels;
      actualMirrorFormats[i] = info[i].mirrorFormat;
      mirrorActives[i] = info[i].mirrorActive;
    }
    return noError;
  }
  catch (...)
  {
    return outOfMemory;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureListenMultiV4(
      unsigned int sampleRate,
      unsigned int bufferSizeFrames,
      int captureDeviceID,
      const char *expectedDeviceUid,
      unsigned int laneCount,
      const unsigned int *channels,
      const int *inputChannelOffsets,
      const float *inputGainDbs,
      unsigned int *actualSampleRate,
      uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      unsigned int *actualChannels)
  try
  {
    if (!gPlayer)
      return backendNotInited;
    if (!laneCount || laneCount > kStudioMaxCaptureLanes)
      return invalidParameter;
    if (!channels ||
        !inputChannelOffsets ||
        !inputGainDbs ||
        !actualSampleRate ||
        !sessionStartHostTimeNanos ||
        !captureStartHostTimeNanos ||
        !actualChannels)
      return nullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(actualSampleRate),
        outputSpan(sessionStartHostTimeNanos),
        outputSpan(captureStartHostTimeNanos),
        outputSpan(actualChannels, laneCount)}))
      return invalidParameter;
    CaptureFormat format;
    format.expectedDeviceUid = expectedDeviceUid;
    format.listenOnly = true;
    CaptureLaneConfig lanes[kStudioMaxCaptureLanes];
    for (unsigned i = 0; i < laneCount; ++i)
    {
      lanes[i].channels = channels[i];
      lanes[i].offset = inputChannelOffsets[i];
      lanes[i].gainDb = inputGainDbs[i];
    }
    CaptureStartInfo info[kStudioMaxCaptureLanes]{};
    const auto result = gPlayer->startMulti(lanes, laneCount, sampleRate, bufferSizeFrames,
                                             captureDeviceID, format, info);
    if (result != noError)
      return result;
    *actualSampleRate = info[0].sampleRate;
    *sessionStartHostTimeNanos = info[0].sessionStartHostTimeNanos;
    *captureStartHostTimeNanos = info[0].captureStartHostTimeNanos;
    for (unsigned i = 0; i < laneCount; ++i)
    {
      actualChannels[i] = info[i].channels;
    }
    return noError;
  }
  catch (...)
  {
    return outOfMemory;
  }

  FFI_PLUGIN_EXPORT enum CaptureControlResult pauseCaptureMultiV4(
      unsigned int laneCapacity,
      uint64_t *pauseHostTimeNanos,
      uint64_t *takeFrameCount,
      unsigned int *inputDeviceStopped,
      unsigned int *laneCount,
      uint64_t *fileFrameCounts,
      uint64_t *mirrorFrameCounts,
      uint64_t *writerOverflowFrames,
      uint64_t *writerSilenceFrames,
      unsigned int *writerFailed,
      unsigned int *flushed)
  try
  {
    if (!gPlayer)
      return captureControlBackendNotInitialized;
    if (!laneCapacity)
      return captureControlInvalidParameter;
    if (!pauseHostTimeNanos ||
        !takeFrameCount ||
        !inputDeviceStopped ||
        !laneCount ||
        !fileFrameCounts ||
        !mirrorFrameCounts ||
        !writerOverflowFrames ||
        !writerSilenceFrames ||
        !writerFailed ||
        !flushed)
      return captureControlNullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(pauseHostTimeNanos),
        outputSpan(takeFrameCount),
        outputSpan(inputDeviceStopped),
        outputSpan(laneCount),
        outputSpan(fileFrameCounts, laneCapacity),
        outputSpan(mirrorFrameCounts, laneCapacity),
        outputSpan(writerOverflowFrames, laneCapacity),
        outputSpan(writerSilenceFrames, laneCapacity),
        outputSpan(writerFailed, laneCapacity),
        outputSpan(flushed, laneCapacity)}))
      return captureControlInvalidParameter;
    CaptureBatch<CapturePauseInfo> batch;
    const auto result = gPlayer->pauseMulti(laneCapacity, &batch);
    if (result != captureControlOk)
      return result;
    *pauseHostTimeNanos = batch.lanes[0].pauseHostTimeNanos;
    *takeFrameCount = batch.lanes[0].takeFrameCount;
    *inputDeviceStopped = batch.lanes[0].inputDeviceStopped;
    *laneCount = batch.count;
    for (unsigned i = 0; i < batch.count; ++i)
    {
      fileFrameCounts[i] = batch.lanes[i].fileFrameCount;
      mirrorFrameCounts[i] = batch.lanes[i].mirrorFrameCount;
      writerOverflowFrames[i] = batch.lanes[i].writerOverflowFrames;
      writerSilenceFrames[i] = batch.lanes[i].writerSilenceFrames;
      writerFailed[i] = batch.lanes[i].writerFailed;
      flushed[i] = batch.lanes[i].flushed;
    }
    return captureControlOk;
  }
  catch (...)
  {
    return captureControlDeviceFailed;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors stopCaptureMultiV4(
      unsigned int laneCapacity,
      unsigned int *sampleRate,
      uint64_t *frameCount,
      uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos,
      uint64_t *firstInputBufferHostTimeNanos,
      uint64_t *firstInputBufferFrameIndex,
      uint64_t *captureStopHostTimeNanos,
      unsigned int *laneCount,
      unsigned int *channels,
      uint64_t *laneFrameCounts,
      unsigned int *mirrorFormats,
      unsigned int *mirrorSucceeded,
      uint64_t *mirrorFrameCounts,
      uint64_t *writerOverflowFrames,
      uint64_t *writerSilenceFrames,
      unsigned int *writerFailed)
  try
  {
    if (!gPlayer)
      return backendNotInited;
    if (!laneCapacity)
      return invalidParameter;
    if (!sampleRate ||
        !frameCount ||
        !sessionStartHostTimeNanos ||
        !captureStartHostTimeNanos ||
        !firstInputBufferHostTimeNanos ||
        !firstInputBufferFrameIndex ||
        !captureStopHostTimeNanos ||
        !laneCount ||
        !channels ||
        !laneFrameCounts ||
        !mirrorFormats ||
        !mirrorSucceeded ||
        !mirrorFrameCounts ||
        !writerOverflowFrames ||
        !writerSilenceFrames ||
        !writerFailed)
      return nullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(sampleRate),
        outputSpan(frameCount),
        outputSpan(sessionStartHostTimeNanos),
        outputSpan(captureStartHostTimeNanos),
        outputSpan(firstInputBufferHostTimeNanos),
        outputSpan(firstInputBufferFrameIndex),
        outputSpan(captureStopHostTimeNanos),
        outputSpan(laneCount),
        outputSpan(channels, laneCapacity),
        outputSpan(laneFrameCounts, laneCapacity),
        outputSpan(mirrorFormats, laneCapacity),
        outputSpan(mirrorSucceeded, laneCapacity),
        outputSpan(mirrorFrameCounts, laneCapacity),
        outputSpan(writerOverflowFrames, laneCapacity),
        outputSpan(writerSilenceFrames, laneCapacity),
        outputSpan(writerFailed, laneCapacity)}))
      return invalidParameter;
    CaptureBatch<CaptureStopInfo> batch;
    const auto result = gPlayer->stopMulti(laneCapacity, &batch);
    if (result != noError)
      return result;
    *sampleRate = batch.lanes[0].sampleRate;
    *frameCount = batch.frames;
    *sessionStartHostTimeNanos = batch.lanes[0].sessionStartHostTimeNanos;
    *captureStartHostTimeNanos = batch.lanes[0].captureStartHostTimeNanos;
    *firstInputBufferHostTimeNanos = batch.lanes[0].firstInputBufferHostTimeNanos;
    *firstInputBufferFrameIndex = batch.lanes[0].firstInputBufferFrameIndex;
    *captureStopHostTimeNanos = batch.lanes[0].captureStopHostTimeNanos;
    *laneCount = batch.count;
    for (unsigned i = 0; i < batch.count; ++i)
    {
      channels[i] = batch.lanes[i].channels;
      laneFrameCounts[i] = batch.lanes[i].frameCount;
      mirrorFormats[i] = batch.lanes[i].mirrorFormat;
      mirrorSucceeded[i] = batch.lanes[i].mirrorSucceeded;
      mirrorFrameCounts[i] = batch.lanes[i].mirrorFrameCount;
      writerOverflowFrames[i] = batch.lanes[i].writerOverflowFrames;
      writerSilenceFrames[i] = batch.lanes[i].writerSilenceFrames;
      writerFailed[i] = batch.lanes[i].writerFailed;
    }
    return noError;
  }
  catch (...)
  {
    return outOfMemory;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureLevelSnapshotsMultiV4(
      unsigned int laneCapacity,
      uint64_t *frameCount,
      unsigned int *laneCount,
      float *currentPeaks,
      float *currentRmss,
      float *peaksSinceLastRead,
      float *heldPeaks)
  try
  {
    if (!gPlayer)
      return backendNotInited;
    if (!laneCapacity)
      return invalidParameter;
    if (!frameCount ||
        !laneCount ||
        !currentPeaks ||
        !currentRmss ||
        !peaksSinceLastRead ||
        !heldPeaks)
      return nullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(frameCount),
        outputSpan(laneCount),
        outputSpan(currentPeaks, laneCapacity),
        outputSpan(currentRmss, laneCapacity),
        outputSpan(peaksSinceLastRead, laneCapacity),
        outputSpan(heldPeaks, laneCapacity)}))
      return invalidParameter;
    CaptureBatch<CaptureLevelInfo> batch;
    const auto result = gPlayer->levelsMulti(laneCapacity, &batch);
    if (result != noError)
      return result;
    *frameCount = batch.frames;
    *laneCount = batch.count;
    for (unsigned i = 0; i < batch.count; ++i)
    {
      currentPeaks[i] = batch.lanes[i].currentPeak;
      currentRmss[i] = batch.lanes[i].currentRms;
      peaksSinceLastRead[i] = batch.lanes[i].peakSinceLastRead;
      heldPeaks[i] = batch.lanes[i].heldPeak;
    }
    return noError;
  }
  catch (...)
  {
    return outOfMemory;
  }

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureHealthMultiV4(
      unsigned int laneCapacity,
      unsigned int *laneCount,
      uint64_t *writtenFrames,
      uint64_t *overflowFrames,
      uint64_t *silenceFrames,
      unsigned int *writerFailed,
      unsigned int *mirrorActive,
      unsigned int *mirrorFailed)
  try
  {
    if (!laneCapacity)
      return invalidParameter;
    if (!laneCount ||
        !writtenFrames ||
        !overflowFrames ||
        !silenceFrames ||
        !writerFailed ||
        !mirrorActive ||
        !mirrorFailed)
      return nullPointer;
    if (!distinctCaptureOutputs({
        outputSpan(laneCount),
        outputSpan(writtenFrames, laneCapacity),
        outputSpan(overflowFrames, laneCapacity),
        outputSpan(silenceFrames, laneCapacity),
        outputSpan(writerFailed, laneCapacity),
        outputSpan(mirrorActive, laneCapacity),
        outputSpan(mirrorFailed, laneCapacity)}))
      return invalidParameter;
    struct Request
    {
      unsigned capacity;
      CaptureBatch<CaptureHealthInfo> batch;
    } request{laneCapacity, {}};
    const auto result = soloud_fork::withPlayerOperation(
        [](Player &player, void *opaque) {
          auto &r = *static_cast<Request *>(opaque);
          return player.healthSnapshotMulti(r.capacity, &r.batch);
        }, &request);
    const auto &batch = request.batch;
    if (result != noError)
      return result;
    *laneCount = batch.count;
    for (unsigned i = 0; i < batch.count; ++i)
    {
      writtenFrames[i] = batch.lanes[i].writtenFrames;
      overflowFrames[i] = batch.lanes[i].overflowFrames;
      silenceFrames[i] = batch.lanes[i].silenceFrames;
      writerFailed[i] = batch.lanes[i].writerFailed;
      mirrorActive[i] = batch.lanes[i].mirrorActive;
      mirrorFailed[i] = batch.lanes[i].mirrorFailed;
    }
    return noError;
  }
  catch (...)
  {
    return outOfMemory;
  }
}
