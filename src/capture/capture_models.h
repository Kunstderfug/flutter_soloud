#pragma once

#include "soloud/src/backend/miniaudio/miniaudio.h"

#include <cstdint>

enum CaptureMirrorFormat
{
  captureMirrorNone = 0,
  captureMirrorFlac = 1,
  captureMirrorWavPack = 2,
};

struct CaptureDevice
{
  char *name;
  unsigned int isDefault;
  unsigned int id;
  ma_device_id deviceId;
};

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

struct CapturePauseInfo
{
  // Host time (same clock as the clock snapshot) when input stopped being
  // kept. No later input frame is in the take.
  uint64_t pauseHostTimeNanos;
  // Frames the take holds at the pause (the clock snapshot's
  // inputDeviceFrame).
  uint64_t takeFrameCount;
  // Frames written to the WAV file and flushed to disk at the pause. Equal to
  // takeFrameCount unless the flush timed out or the writer failed.
  uint64_t fileFrameCount;
  // Frames handed to the mirror encoder. The encoder may still hold the last
  // partial block in memory until stop.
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
