/// Declarations of the FFI_PLUGIN_EXPORT entry points that only this fork of
/// flutter_soloud adds. They live here, not in the upstream `src/bindings.h`,
/// so upstream merges touch fewer lines. `src/bindings.h` includes this header
/// at its end, so every file that includes it still sees the whole native ABI,
/// and both headers are ffigen entry points (see ffigen.yaml).
///
/// Definitions: `src/fork/fork_bindings.cpp` (engine power, capture and voice
/// groups), `src/fork/capture_multi_bindings.cpp` (V4 capture), `src/clap_bindings.cpp` (CLAP plugin hosting) and
/// `src/fork/vst3_reset.cpp` (the fork's part of VST3 hosting).

#pragma once

#ifndef FORK_BINDINGS_H
#define FORK_BINDINGS_H

// The macros, enums and typedefs these declarations use.
#include "../bindings.h"
#include "studio_codec_types.h"

#ifdef __cplusplus
extern "C"
{
#endif

#ifndef __EMSCRIPTEN__
  /// File-only peak jobs. No engine or audio device is required. One worker
  /// owns step/copy; cancel and close may run concurrently from any thread.
  /// State: 0 reading, 1 complete (integrity checked), 2 cancelled.
  typedef struct SoloudPeakInfo {
    uint64_t totalFrames;
    uint64_t completedFrames;
    uint32_t sampleRate;
    uint32_t channels;
    uint32_t bucketCount;
    uint32_t state;
  } SoloudPeakInfo;

  /// Creates only a token; file opening and metadata decoding happen in step.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_peakCreate(
      const char *path, uint32_t bucketsPerSecond, uint64_t *outHandle);
  /// Returns audioFormatNotSupported for channel layouts a legacy reader may
  /// support; invalidParameter for waveform dimension/resource limits (never
  /// retry those in a legacy reader); notImplemented when the reader is absent.
  /// Processes at most 64 blocks, yielding after 65536 PCM frames (plus
  /// the last block's remainder). Decoder callbacks check cancellation.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_peakStep(
      uint64_t handle, SoloudPeakInfo *outInfo);
  /// Copies already completed buckets, never an unfinished bucket.
  /// A cancel racing step -> copy does not invalidate those buckets.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_peakCopy(
      uint64_t handle, uint32_t firstBucket, uint32_t count, int16_t *outPairs);
  /// Sets a flag checked by decoder callbacks; never waits for file I/O.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_peakCancel(uint64_t handle);
  /// Idempotent. Retires the token; an in-flight step owns its resources
  /// until it returns. The worker should close in finally, before it exits.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_peakClose(uint64_t handle);

  // Tokens can cross isolates. Only open and read perform file I/O.
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_create_token(uint64_t *handleOut);
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_cancel(uint64_t handle);
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_close(uint64_t handle);
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_open_token(
      uint64_t handle, const char *path, uint32_t expectedFormat,
      uint32_t strictImportValidation, uint32_t buildSeekTable, StudioMediaInfo *infoOut);
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_info(uint64_t handle, StudioMediaInfo *infoOut);
  FFI_PLUGIN_EXPORT StudioCodecResult studio_media_decoder_read(
      uint64_t handle, int64_t seekFrame, float *out, uint32_t maxFrames,
      uint32_t *framesOut, uint32_t *skippedMp3FramesOut);

  // Studio file codecs (src/fork/studio_codecs.cpp). No engine or audio device
  // is required and any thread may call them. Paths are UTF-8. Memory use does
  // not grow with the length of the file.
  //
  // The encoders only ever create their output. A path where a file already
  // exists, the input itself included and however the path is spelled or
  // linked, is refused with studioCodecInvalidArgument and that file is left
  // as it was, also when it appears while encoding. The audio is written to a
  // temporary file in the same folder (".studio-*.part"), and only a finished
  // one is renamed to the output's name where the filesystem supports atomic
  // no-replace rename. On filesystems that do not (such as exFAT), publication
  // falls back to copying into a newly created destination file, which exposes
  // a partially written output during the copy and can leave it behind after a
  // crash. A failed call deletes the temporary file.

  /// Writes a mono or stereo 24-bit PCM or 32-bit float WAV as FLAC.
  /// [bitsPerSample] must be 24. 24-bit samples are copied exactly; float
  /// samples are converted like a 24-bit recording. [flacPath] must not exist.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioEncodeWavToFlac(
      const char *wavPath, const char *flacPath, uint32_t bitsPerSample);

  /// Writes a 48 kHz mono or stereo 24-bit PCM or 32-bit float WAV as Ogg Opus
  /// with exactly the same number of frames. [bitrate] is 6000 to 510000 bits
  /// per second. [opusPath] must not exist.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioEncodeWavToOpus(
      const char *wavPath, const char *opusPath, uint32_t bitrate);

  /// Opens a mono or stereo Ogg Opus file for decoding, after checking the
  /// structure of the whole file. Close the handle when done.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderOpen(
      const char *path, uint64_t *outHandle, StudioOpusInfo *outInfo);

  /// Decodes up to [maxFrames] interleaved float frames, already trimmed at
  /// both ends. [outFrames] is less than [maxFrames] only at the end, and 0
  /// once everything was read.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderRead(
      uint64_t handle, float *outSamples, uint32_t maxFrames,
      uint32_t *outFrames);

  /// Idempotent. A read running on another thread finishes first.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderClose(
      uint64_t handle);

  /// Decodes the whole file and checks that it yields the frames its granule
  /// positions promise. [outInfo] is only filled in when it does.
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioCountOpusFrames(
      const char *path, StudioOpusInfo *outInfo);
#endif

  // Engine power: domain-idle output stop.

  /// Nonblocking one-shot domain-idle stop. False means unavailable or busy;
  /// the caller may retry. True means queued, not that stopping has completed.
  FFI_PLUGIN_EXPORT bool requestAudioDeviceIdleStop();

  // Native capture (src/capture/).

  /// List capture/input devices.
  FFI_PLUGIN_EXPORT void listCaptureDevices(char **devicesName, int **deviceId,
                                            int **isDefault, int *n_devices);

  FFI_PLUGIN_EXPORT void freeListCaptureDevices(char **devicesName,
                                                int **deviceId, int **isDefault,
                                                int n_devices);

  /// listCaptureDevices() with the size of the caller's arrays and each
  /// device's input channels: 1, 2 (also for more than 2), or 0 when the
  /// system does not say. At most [capacity] entries are written to each
  /// array and [count] of them are set; [available] is how many devices there
  /// are. Ids are the ones startCapture() and startCaptureV2() take. Release
  /// the names with freeListCaptureDevicesV2(); the arrays stay the caller's.
  /// The arrays may be null when [capacity] is 0. Arrays and counters that
  /// overlap are refused with invalidParameter and nothing is written.
  FFI_PLUGIN_EXPORT enum PlayerErrors listCaptureDevicesV2(
      char **names, unsigned int *ids, unsigned int *isDefault,
      unsigned int *nativeChannels, unsigned int capacity, unsigned int *count,
      unsigned int *available);

  /// V2 array contract, with up to 64 channels and owned UID strings.
  FFI_PLUGIN_EXPORT enum PlayerErrors listCaptureDevicesV3(
      char **names, unsigned int *ids, unsigned int *isDefault,
      unsigned int *nativeChannels, char **deviceUids,
      unsigned int capacity, unsigned int *count,
      unsigned int *available);
  FFI_PLUGIN_EXPORT void freeListCaptureDevicesV3(
      char **names, char **deviceUids, unsigned int count);

  /// Frees the [count] names listCaptureDevicesV2() returned and clears them.
  FFI_PLUGIN_EXPORT void freeListCaptureDevicesV2(char **names,
                                                  unsigned int count);

  FFI_PLUGIN_EXPORT enum PlayerErrors
  startCapture(char *path, unsigned int sampleRate, unsigned int channels,
               unsigned int bufferSizeFrames, float inputGainDb,
               int captureDeviceID, char *mirrorPath,
               unsigned int mirrorFormat, unsigned int mirrorBitsPerSample,
               unsigned int *actualSampleRate, unsigned int *actualChannels,
               uint64_t *sessionStartHostTimeNanos,
               uint64_t *captureStartHostTimeNanos,
               unsigned int *actualMirrorFormat, unsigned int *mirrorActive);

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
      unsigned int *mirrorActive);

  /// startCapture() with the file format spelled out. [wavBitsPerSample] is
  /// 24 (PCM) or 32 (float). [mirrorFormat] is 0 none, 1 FLAC, 2 WavPack or
  /// 3 Ogg Opus. A FLAC mirror needs [mirrorBitsPerSample] 24 and a rate of
  /// FLAC's streamable subset: up to 65535 Hz, or a multiple of 10 up to
  /// 655350 Hz. An Opus mirror needs 48000 Hz and [mirrorBitrate] from 6000 to
  /// 510000 bits per second; the others ignore the bitrate. A format that
  /// cannot be recorded exactly as asked is refused before any file or device
  /// is opened: invalidParameter, audioFormatNotSupported (also WavPack in a
  /// build without it), or xiphLibsNotFound.
  ///
  /// Both files must be new. An existing file at either path, or a mirror path
  /// that leads to the WAV, is refused with invalidParameter; existing files
  /// are never changed. Only when storage fails for the mirror does the WAV
  /// record alone, with [mirrorActive] 0. A mirror codec that cannot start is
  /// audioFormatNotSupported and running out of memory is outOfMemory; both
  /// leave no file behind.
  ///
  /// More [channels] than the input has are refused with
  /// audioFormatNotSupported, also when the system would open a stereo stream
  /// on mono hardware, so a mono input cannot make a stereo file; mono
  /// from a stereo input is fine. The input's own sample rate may differ from
  /// [sampleRate], for example a 44.1 kHz microphone recorded at 48 kHz: that
  /// conversion is intended and supported.
  FFI_PLUGIN_EXPORT enum PlayerErrors
  startCaptureV2(char *path, unsigned int sampleRate, unsigned int channels,
                 unsigned int bufferSizeFrames, float inputGainDb,
                 int captureDeviceID, unsigned int wavBitsPerSample,
                 char *mirrorPath, unsigned int mirrorFormat,
                 unsigned int mirrorBitsPerSample, unsigned int mirrorBitrate,
                 unsigned int *actualSampleRate, unsigned int *actualChannels,
                 uint64_t *sessionStartHostTimeNanos,
                 uint64_t *captureStartHostTimeNanos,
                 unsigned int *actualMirrorFormat, unsigned int *mirrorActive);

  /// startCaptureAndPlay() with the file format and rules of startCaptureV2().
  /// A volume, pan, position or gain that is not a finite number is refused
  /// with invalidParameter before any file or device is opened.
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
      unsigned int *mirrorActive);

  /// Strict V2 files with a zero-based mono or even stereo offset.
  /// -1 keeps legacy mixing. A nonempty UID must match the selected input.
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
                 unsigned int *actualMirrorFormat, unsigned int *mirrorActive);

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
      unsigned int *mirrorActive);

  /// V4 arrays follow lane order. Outputs must be disjoint. A short
  /// capacity leaves the running take and all interval peaks unchanged.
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
      unsigned int *mirrorActives);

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
      unsigned int *actualChannels);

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
      unsigned int *flushed);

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
      unsigned int *writerFailed);

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureLevelSnapshotsMultiV4(
      unsigned int laneCapacity,
      uint64_t *frameCount,
      unsigned int *laneCount,
      float *currentPeaks,
      float *currentRmss,
      float *peaksSinceLastRead,
      float *heldPeaks);

  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureHealthMultiV4(
      unsigned int laneCapacity,
      unsigned int *laneCount,
      uint64_t *writtenFrames,
      uint64_t *overflowFrames,
      uint64_t *silenceFrames,
      unsigned int *writerFailed,
      unsigned int *mirrorActive,
      unsigned int *mirrorFailed);

  /// Fileless capture for levels and optional live monitoring.
  FFI_PLUGIN_EXPORT enum PlayerErrors startCaptureListenV3(
      unsigned int sampleRate, unsigned int channels, unsigned int bufferSizeFrames,
      float inputGainDb, int captureDeviceID, int inputChannelOffset,
      const char *expectedDeviceUid, unsigned int *actualSampleRate,
      unsigned int *actualChannels, uint64_t *sessionStartHostTimeNanos,
      uint64_t *captureStartHostTimeNanos);

  FFI_PLUGIN_EXPORT enum PlayerErrors
  stopCapture(unsigned int *sampleRate, unsigned int *channels,
              uint64_t *frameCount, uint64_t *sessionStartHostTimeNanos,
              uint64_t *captureStartHostTimeNanos,
              uint64_t *firstInputBufferHostTimeNanos,
              uint64_t *firstInputBufferFrameIndex,
              uint64_t *captureStopHostTimeNanos, unsigned int *mirrorFormat,
              unsigned int *mirrorSucceeded, uint64_t *mirrorFrameCount,
              uint64_t *writerOverflowFrames, uint64_t *writerSilenceFrames,
              unsigned int *writerFailed);

  FFI_PLUGIN_EXPORT enum PlayerErrors cancelCapture();

  FFI_PLUGIN_EXPORT int isCaptureRecording();

  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureClockSnapshot(uint64_t *hostTimeNanos,
                          uint64_t *sessionStartHostTimeNanos,
                          unsigned int *sampleRate,
                          uint64_t *inputDeviceFrame);

  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureLevelSnapshot(float *currentPeak, float *currentRms,
                          float *peakSinceLastRead, float *heldPeak,
                          uint64_t *frameCount);

  /// Input latency of the active capture session in seconds: how long sound
  /// at the microphone takes to reach the end of the buffer handed to the
  /// capture callback. 0 when nothing is recording or the back end does not
  /// report it.
  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureInputLatency(double *seconds);

  /// The clock snapshot with the pause facts. inputDeviceFrame counts the
  /// take's frames, so it does not move while paused. pausedNanos is every
  /// finished pause plus the current one. The last-pause/resume times and
  /// the first input after the last resume are 0 until they happen.
  /// lastInputBufferEndFrame and lastInputBufferHostTimeNanos describe the
  /// same buffer: the take frame count right after the latest kept input
  /// buffer and the host time it reached the capture callback (both 0 until
  /// the first kept buffer).
  FFI_PLUGIN_EXPORT enum PlayerErrors getCaptureClockSnapshotWithPause(
      uint64_t *hostTimeNanos, uint64_t *sessionStartHostTimeNanos,
      unsigned int *sampleRate, uint64_t *inputDeviceFrame,
      unsigned int *paused, uint64_t *pausedNanos, unsigned int *pauseCount,
      uint64_t *lastPauseHostTimeNanos, uint64_t *lastResumeHostTimeNanos,
      uint64_t *lastResumeFirstInputHostTimeNanos,
      uint64_t *lastInputBufferEndFrame,
      uint64_t *lastInputBufferHostTimeNanos);

  /// How the running take's files are doing, also while paused. Frames written
  /// to the WAV file, input frames that did not fit in the writer's queue, the
  /// silent frames written in their place, and 0 or 1 for: a write to the WAV
  /// file failed, the mirror file is being written, the mirror could not be
  /// started or a write to it failed. The failures stay set. Never waits for
  /// the disk. Any thread may call it at any time, also while another one
  /// starts, stops or cancels a take or disposes the engine. All values are of
  /// one take. invalidParameter when nothing is recording or the take is
  /// ending, backendNotInited without an engine; then nothing is written.
  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureHealth(uint64_t *writtenFrames, uint64_t *overflowFrames,
                   uint64_t *silenceFrames, unsigned int *writerFailed,
                   unsigned int *mirrorActive, unsigned int *mirrorFailed);

  /// Live monitoring: the running take's input, after its input gain, played
  /// on the output device. It is mixed in last, so the take's files, the mixer
  /// output stream and the analyzers never contain it.
  ///
  /// The route generation starts at 1 and grows each time monitoring is
  /// revoked: by revokeCaptureMonitor(), when the take is paused or ends, and
  /// when the output device is opened, replaced, rerouted, interrupted, stopped
  /// or closed. It grows again when a pause, an interruption or a change of
  /// output is over, so a generation read during one is of no use after it. Works without an engine. nullPointer for a null argument.
  ///
  /// outputDeviceId is the output device that route generation applies to: on
  /// macOS its CoreAudio AudioObjectID, read in one step with the generation. 0
  /// on every other platform, while the output is being replaced, rerouted or
  /// interrupted, while the take is paused, when no output device is open, and
  /// when the output is not known. A device that is only stopped keeps its id.
  /// Also 0 after that device was removed, even if macOS goes on playing on the
  /// default output, or after a reroute failed, until the output is changed or
  /// opened again.
  FFI_PLUGIN_EXPORT enum PlayerErrors
  getCaptureMonitorState(uint64_t *routeGeneration, unsigned int *enabled,
                         float *volume, uint32_t *outputDeviceId);

  /// Turns monitoring off at once, makes the buffered input unplayable and
  /// returns the new route generation. Any thread may call it at any time: it
  /// takes no lock and never waits.
  FFI_PLUGIN_EXPORT uint64_t revokeCaptureMonitor();

  /// Turns monitoring on, or changes its volume, if [expectedGeneration] is
  /// still the route generation. Read the generation first, then check that
  /// the output is safe to monitor on, then call this: an output that changed
  /// in between is refused. invalidParameter, with monitoring as it was, for
  /// another generation, while the output is being replaced or is interrupted,
  /// when no take is running or it is paused, and for a volume that is not
  /// finite or not in 0 to 2. notImplemented where nothing tells that the output
  /// moved to other hardware (OpenSL ES, PulseAudio, ALSA).
  /// audioFormatNotSupported for devices whose sample rates and periods need
  /// more buffer than there is. backendNotInited without an engine. It does not
  /// start the output device.
  ///
  /// [enabled] 0 always turns monitoring off and makes the buffered input
  /// unplayable, whatever the generation and with or without an engine. The
  /// volume is stored if it is valid; if not, the result is invalidParameter.
  FFI_PLUGIN_EXPORT enum PlayerErrors
  setCaptureMonitor(unsigned int enabled, float volume,
                    uint64_t expectedGeneration);

  /// Pause the capture session: no input is kept, the input device is
  /// stopped where it can be (releasing the microphone) and the WAV file is
  /// written out and flushed. Files stay open. A wrong state changes nothing.
  FFI_PLUGIN_EXPORT enum CaptureControlResult
  pauseCapture(uint64_t *pauseHostTimeNanos, uint64_t *takeFrameCount,
               uint64_t *fileFrameCount, uint64_t *mirrorFrameCount,
               uint64_t *writerOverflowFrames, uint64_t *writerSilenceFrames,
               unsigned int *writerFailed, unsigned int *flushed,
               unsigned int *inputDeviceStopped);

  /// Resume a paused capture session. New input is written right after the
  /// last frame kept before the pause, at resumeFrameIndex.
  FFI_PLUGIN_EXPORT enum CaptureControlResult
  resumeCapture(uint64_t *resumeHostTimeNanos, uint64_t *resumeFrameIndex,
                uint64_t *pausedNanos, unsigned int *inputDeviceStarted);

  // Voice groups: one-deadline group start.

  /// Atomically schedule all prepared members of a voice group at one
  /// absolute engine deadline. Any failure leaves every member unchanged.
  FFI_PLUGIN_EXPORT enum VoiceGroupStartResult scheduleVoiceGroupStartAt(
      unsigned int voiceGroupHandle, unsigned int requiredMainHandle,
      int expectedMemberCount, double engineDeadline);

  // Voice groups: handoff from playing voices to prepared ones.

  /// Pause the outgoing voices at the end of a fade to silence and release the
  /// paused incoming voices with a fade in of the same length, in one
  /// audio-mutex hold, so the mixer never sees one without the other. The
  /// lists hold 1..64 voice handles each, with no voice groups and no handle
  /// twice. fadeSeconds 0 switches at once; with audio rendered ahead that is
  /// at the write head, as any other fade.
  ///
  /// The two sides line up in the output only when they play through the same
  /// active buses, within the active voice limit, with their data ready. An
  /// outgoing voice that is already paused counts and stays paused.
  ///
  /// noError: both sides have changed. Any other result: neither has.
  /// backendNotInited: the engine is not initialized. nullPointer: a list is
  /// null. invalidParameter: a bad count, fade or handle, or an incoming voice
  /// that is not paused, is stopping or is scheduled. soundHandleNotFound: an
  /// incoming voice is gone, or no outgoing voice is left; outgoing voices
  /// that ended are ignored while another is there.
  FFI_PLUGIN_EXPORT enum PlayerErrors handoffVoiceGroups(
      const unsigned int *outgoing, int outgoingCount,
      const unsigned int *incoming, int incomingCount, double fadeSeconds);

  // Playback anchors: exact played-position reading.

  /// Under one audio-mutex hold, where each voice's next unread source frame
  /// is heard on the engine timeline. outValues gets 9 doubles per handle:
  /// anchor frame, anchor time (NaN when paused), frames per engine second,
  /// resampler lag, base rate, loop start (-1 if not looping), effective loop
  /// end (-1 if not looping), pass time and bus handle. outStates gets one
  /// PlaybackAnchorState per handle. count is 1..64.
  FFI_PLUGIN_EXPORT enum PlayerErrors getPlaybackAnchors(
      const unsigned int *handles, int count, double *outEngineTime,
      double *outValues, int *outStates);

  /// seek with a double time, so a far position lands on its exact source
  /// frame. A negative time seeks to 0; NaN or infinity is invalidParameter.
  FFI_PLUGIN_EXPORT enum PlayerErrors seekPrecise(unsigned int handle,
                                                  double seconds);

  FFI_PLUGIN_EXPORT enum PlayerErrors seekFrame(unsigned int handle, uint64_t frame);

  // Voice envelope: sample-accurate clip gain, fades and loop-boundary ramps.

  /// Gives one voice an envelope, or replaces the one it has. All frames are at
  /// the engine's output rate; frame 0 is the first one the voice produced
  /// after its start. A curve is 0 (no fade), 1 (linear) or 2 (equal power); a
  /// length of 0 turns that part off, and so does a negative boundaryOutStart.
  /// The formulas are in soloud_fork_voice_envelope.h. A clip gain that is
  /// negative or not finite, a negative length, an unknown curve or a voice
  /// group handle is invalidParameter; a handle that plays nothing is
  /// soundHandleNotFound. Nothing changes on an error.
  FFI_PLUGIN_EXPORT enum PlayerErrors setVoiceEnvelope(
      unsigned int handle, float clipGain, int64_t fadeInStart,
      int64_t fadeInLength, int32_t fadeInCurve, int64_t fadeOutStart,
      int64_t fadeOutLength, int32_t fadeOutCurve, int64_t boundaryInLength,
      int64_t boundaryOutStart, int64_t boundaryOutLength);

  /// Takes the envelope of one voice away. noError when it has none.
  FFI_PLUGIN_EXPORT enum PlayerErrors clearVoiceEnvelope(unsigned int handle);

#ifndef __EMSCRIPTEN__
  // Loop gap: silence between two loops.

  /// Sets the silence a looping voice, or every voice of a group, plays
  /// between its loop end and its loop start. [seconds] is clamped to 0..5; 0
  /// wraps at once. NaN or infinity is invalidParameter. A handle that is no
  /// longer valid is ignored.
  FFI_PLUGIN_EXPORT enum PlayerErrors setLoopGap(unsigned int handle,
                                                 double seconds);
#endif // __EMSCRIPTEN__

  // Loaded-source loudness (src/fork/loaded_source_loudness.cpp).

  /// Describes the float PCM sound [soundHash] keeps in memory, for
  /// measureLoadedSourceLoudness(). 64-bit values are split into 32-bit
  /// halves so the web needs no BigInt. Every output is zeroed first and
  /// stays zero unless the result is loadedSourceLoudnessOk. Never waits for
  /// a lock: busy means try again later.
  FFI_PLUGIN_EXPORT enum LoadedSourceLoudnessStatus getLoadedSourcePcmInfo(
      unsigned int soundHash, unsigned int *serialHi, unsigned int *serialLo,
      unsigned int *generationHi, unsigned int *generationLo,
      unsigned int *sampleRate, unsigned int *channels,
      unsigned int *frameCount);

  /// Measures [frameCount] (1..65536) frames from [startFrame] of the sound
  /// getLoadedSourcePcmInfo() described with this serial and generation:
  /// BS.1770 K-weighted channel-summed power per [binFrames] bin (the 100 ms
  /// bin of its rate). [filterState] (8 doubles, zero for the first step)
  /// carries the filters into the next step. Steps start on a bin and every
  /// step but the last covers whole bins. All or nothing: [filterState] and
  /// [outPowers] change, and [powersWritten] is set, only on
  /// loadedSourceLoudnessOk; [powersWritten] is 0 otherwise.
  FFI_PLUGIN_EXPORT enum LoadedSourceLoudnessStatus measureLoadedSourceLoudness(
      unsigned int soundHash, unsigned int serialHi, unsigned int serialLo,
      unsigned int generationHi, unsigned int generationLo,
      unsigned int startFrame, unsigned int frameCount, unsigned int binFrames,
      double *filterState, double *outPowers, unsigned int maxPowers,
      unsigned int *powersWritten);

  // ---------------------------------------------------------------------------
  // CLAP plugin hosting (src/clap_bindings.cpp). Declared on every native
  // platform; without SOLOUD_ENABLE_CLAP (the `enable_clap` user define, macOS
  // only) the functions are inert stubs that initialise every output. The web
  // build does not compile clap_bindings.cpp, so they are not declared there.
  // ---------------------------------------------------------------------------
#ifndef __EMSCRIPTEN__

  /// Returns 1 if flutter_soloud was compiled with SOLOUD_ENABLE_CLAP (macOS
  /// only), or 0 otherwise.
  FFI_PLUGIN_EXPORT int soloud_clapIsSupported(void);

  /// Writes the CLAP version of the headers this host was built against, or
  /// 0.0.0 when CLAP hosting is not compiled in. Null outputs are skipped.
  FFI_PLUGIN_EXPORT void soloud_clapGetHostClapVersion(
      unsigned int *outMajor,
      unsigned int *outMinor,
      unsigned int *outRevision);

  /// Lists the plugins of the .clap bundle at [bundlePath] as parallel arrays
  /// of [outCount] strings: plugin ids, names, vendors, versions and features
  /// (joined with ';'). Free them with soloud_clapFreeScanResults(). Every
  /// output is cleared first. Callable from any non-audio thread that holds
  /// no lock the main thread may need: the scan runs on, and waits for, the
  /// main thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapScanBundle(
      const char *bundlePath,
      int *outCount,
      char ***outIds,
      char ***outNames,
      char ***outVendors,
      char ***outVersions,
      char ***outFeatures);

  /// Frees the arrays returned by soloud_clapScanBundle(). Null arrays are
  /// skipped.
  FFI_PLUGIN_EXPORT void soloud_clapFreeScanResults(
      int count,
      char **ids,
      char **names,
      char **vendors,
      char **versions,
      char **features);

  /// Creates, inits and activates the audio effect [pluginId] of the bundle
  /// at [bundlePath] for [sampleRate] Hz, blocks of up to [maxBlockSize]
  /// (1..65536) frames and a bus of [channels] (1..32). Writes a positive
  /// handle to [outPluginHandle] on success and 0 otherwise. Callable from any
  /// non-audio thread that holds no lock the main thread may need: the plugin
  /// calls run on, and wait for, the main thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapLoadEffect(
      const char *bundlePath,
      const char *pluginId,
      unsigned int sampleRate,
      unsigned int maxBlockSize,
      unsigned int channels,
      int *outPluginHandle);

  /// Unloads [pluginHandle]: the audio thread stops using it at once and the
  /// plugin is torn down on the main thread. invalidParameter for an unknown
  /// or already unloaded handle. Callable from any non-audio thread that
  /// holds no lock the main thread may need: it waits for the audio-thread
  /// barrier and the main thread.
  /// Like soloud_clapLoadEffect(), for the instrument [pluginId]: render it
  /// as a custom audio source with soloud_clapGetSourceCallbackPtr() and play
  /// it with soloud_clapSendNote(). Its audio inputs are silent. [channels] is
  /// the source's channel count (1..32); channels past the plugin's main
  /// output are silent.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapLoadInstrument(
      const char *bundlePath,
      const char *pluginId,
      unsigned int sampleRate,
      unsigned int maxBlockSize,
      unsigned int channels,
      int *outPluginHandle);

  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapUnloadPlugin(int pluginHandle);

  /// Unloads all hosted CLAP plugins and releases their modules. Same thread
  /// rules as soloud_clapUnloadPlugin(). A no-op when nothing is loaded.
  FFI_PLUGIN_EXPORT void soloud_clapHostUnloadAll(void);

  /// Returns `clapFilterDspCallback` (a `SoLoudFilterDspCallback_t`) for
  /// `CustomFilterSlot.setNativeCallback(callbackAddress: ...)`, or null when
  /// CLAP hosting is not compiled in.
  FFI_PLUGIN_EXPORT void *soloud_clapGetFilterCallbackPtr(void);

  /// Returns the `userdataAddress` for `CustomFilterSlot.setNativeCallback`
  /// of [pluginHandle] (the handle itself, so a stale one is a no-op), or null
  /// for a non-positive handle or when CLAP hosting is not compiled in.
  FFI_PLUGIN_EXPORT void *soloud_clapGetPluginUserData(int pluginHandle);

  /// Returns `clapSourceDspCallback` (a `SoLoudSourceDspCallback_t`) for
  /// `createCustomAudioSource(dspCallbackAddress: ...)` with the
  /// soloud_clapGetPluginUserData() of an instrument, or null when CLAP
  /// hosting is not compiled in. The source ends once the instrument is
  /// unloaded; it is silent for an effect handle.
  FFI_PLUGIN_EXPORT void *soloud_clapGetSourceCallbackPtr(void);

  /// Queues a note on ([isOn] != 0) or off for [key] (0..127) on [channel]
  /// (0..15) of note port 0, at [sampleOffset] frames into the next rendered
  /// block (clamped to the block). [velocity] (0..1, clamped) is sent as is
  /// to a CLAP-dialect plugin and scaled to 1..127 (on) or 0..127 (off) for
  /// a MIDI one. Any non-audio thread; never waits for the main thread.
  /// invalidParameter for an unknown handle, a value out of range or a
  /// plugin without a supported note dialect; outOfMemory when the queue
  /// (1024 notes) is full.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapSendNote(
      int pluginHandle,
      int isOn,
      int channel,
      int key,
      double velocity,
      unsigned int sampleOffset);

  /// The dialect of note port 0 (ClapNoteDialect), or clapNoteDialectNone for
  /// an unknown handle or a plugin without a note port this host speaks. It
  /// can change when the plugin restarts. Any thread.
  FFI_PLUGIN_EXPORT int soloud_clapGetNoteDialect(int pluginHandle);

  // --- parameters, state, latency, events (plan Phase 3) ----------------------
  // Every output is initialised on every path. Strings are NUL-terminated and
  // truncated to their buffer; a buffer length <= 0 skips that string. An
  // unknown or unloaded handle gives invalidParameter (0 for the counts).
  // "Main hop" calls run on, and wait for, the main thread: call them from a
  // non-audio thread that holds no lock the main thread may need. A main hop
  // returns unknownError when the instance is busy, that is, when it is
  // called re-entrantly from inside one of the plugin's own calls.

  /// The plugin's latency in frames, or 0 (no latency extension, unknown
  /// handle). Any thread.
  FFI_PLUGIN_EXPORT unsigned int soloud_clapGetLatencySamples(int pluginHandle);

  /// The number of parameters, or 0 while the list is being rescanned (a
  /// clapEventParamsRescan follows). Any thread.
  FFI_PLUGIN_EXPORT int soloud_clapGetParameterCount(int pluginHandle);

  /// Describes the parameter at [paramIndex] (0..count-1): its id, name,
  /// module path, plain range, default and CLAP_PARAM_* flags. Any thread.
  /// invalidParameter for an index out of range or while rescanning.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapGetParameterInfo(
      int pluginHandle,
      int paramIndex,
      unsigned int *outParamId,
      char *outName,
      int nameLen,
      char *outModule,
      int moduleLen,
      double *outMin,
      double *outMax,
      double *outDefault,
      unsigned int *outFlags);

  /// The plugin's current plain value of [paramId]. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapGetParameterValue(
      int pluginHandle,
      unsigned int paramId,
      double *outValue);

  /// Formats [value] of [paramId] the plugin's way. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapParameterValueToText(
      int pluginHandle,
      unsigned int paramId,
      double value,
      char *outText,
      int textLen);

  /// Parses [text] into a plain value of [paramId]. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapParameterTextToValue(
      int pluginHandle,
      unsigned int paramId,
      const char *text,
      double *outValue);

  /// Queues [plainValue] (clamped to the range) for [paramId]; the plugin
  /// receives it with its next processed block, or a flush while it does not
  /// process. Any non-audio thread; never waits for the main thread.
  /// unknownError while the list is being rescanned or the queue is full.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapSetParameterValue(
      int pluginHandle,
      unsigned int paramId,
      double plainValue);

  /// Makes parameter [slotParamIndex] (1..15) of the plugin's filter slot
  /// drive [paramId]: each change of the slot value (0..1, from a set, fade
  /// or oscillation) reaches the plugin at the start of the next processed
  /// block, mapped linearly onto the parameter's range (stepped, enum and
  /// bypass parameters rounded). [slotValue] is the slot value the caller
  /// read just before mapping: the first processed block sends the slot
  /// value only when it maps to a different plain value, even if blocks were
  /// skipped in between. NaN when unknown: the standing value is then not
  /// sent unless the slot changed since the last processed block (best
  /// effort). A later parameter-list change re-resolves the mapping, or
  /// drops it when the parameter is gone. invalidParameter for an unknown or
  /// read-only parameter, unknownError while the list is being rescanned.
  /// Any non-audio thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapMapSlotParameter(
      int pluginHandle,
      unsigned int slotParamIndex,
      unsigned int paramId,
      float slotValue);

  /// Stops forwarding filter-slot parameter [slotParamIndex] (1..15).
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapUnmapSlotParameter(
      int pluginHandle,
      unsigned int slotParamIndex);

  /// Saves the plugin's state. On success [outData] is malloc'd: free it with
  /// nativeFree(). An empty state gives null data and size 0. notImplemented
  /// when the plugin has no state extension. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapGetState(
      int pluginHandle,
      unsigned char **outData,
      unsigned int *outSize);

  /// Loads a state saved by soloud_clapGetState(). Parameter edits queued
  /// before the call are dropped, and a clapEventParamsRescan (values, text)
  /// follows. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapSetState(
      int pluginHandle,
      const unsigned char *data,
      unsigned int size);

  /// Takes up to [capacity] pending events into the parallel arrays (types
  /// from ClapHostEventType) and writes how many to [outCount]. Call it again
  /// while it fills the arrays. Any non-audio thread, one at a time per
  /// handle; never waits for the main thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapDrainEvents(
      int pluginHandle,
      int capacity,
      int *outTypes,
      unsigned int *outParamIds,
      double *outValues,
      unsigned int *outFlags,
      int *outCount);

  /// 1 when the plugin offers a cocoa gui (embedded or floating), else 0.
  /// Any thread.
  FFI_PLUGIN_EXPORT int soloud_clapHasEditor(int pluginHandle);

  /// Opens the plugin's gui: embedded in a host window titled [windowTitle],
  /// or the plugin's own floating window. An open editor comes to the front.
  /// invalidParameter without a gui or for an unknown handle; unknownError
  /// when the plugin fails or is busy. Waits for the main thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapOpenEditor(
      int pluginHandle,
      const char *windowTitle);

  /// Closes and destroys the gui if open. No clapEventEditorClosed follows.
  /// Waits for the main thread.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapCloseEditor(int pluginHandle);

  /// 1 while the gui is on screen, else 0. Any thread.
  FFI_PLUGIN_EXPORT int soloud_clapIsEditorOpen(int pluginHandle);

  /// Clears the plugin's sound memory (delay lines, reverb tails) and sets it
  /// up for offline ([offline] != 0) or real-time rendering. Parameters stay.
  /// A block processed meanwhile passes dry. invalidParameter for an unknown
  /// handle. Main hop.
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_clapReset(int pluginHandle,
                                                       int offline);

  // ---------------------------------------------------------------------------
  // VST3 plugin hosting, the fork's part (src/fork/vst3_reset.cpp). Not on the
  // web, which does not compile that file; notImplemented without
  // SOLOUD_ENABLE_VST3.
  // ---------------------------------------------------------------------------

  /// soloud_clapReset() for a VST3 plugin. unknownError when the plugin does
  /// not come back on: it then passes audio through unchanged. Call it on the
  /// main thread, like soloud_vst3LoadPlugin().
  FFI_PLUGIN_EXPORT enum PlayerErrors soloud_vst3Reset(int pluginHandle,
                                                       int offline);
#endif // __EMSCRIPTEN__

#ifdef __cplusplus
}
#endif

#endif // FORK_BINDINGS_H
