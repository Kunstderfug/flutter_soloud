#include <stdint.h>
#include <stdio.h>

#ifndef ENUMS_H
#define ENUMS_H

/// Possible player errors.
///
/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum PlayerErrors {
  /// No error
  noError = 0,
  /// Some parameter is invalid
  invalidParameter = 1,
  /// File not found
  fileNotFound = 2,
  /// File found, but could not be loaded
  fileLoadFailed = 3,
  /// The sound file has already been loaded
  fileAlreadyLoaded = 4,
  /// DLL not found, or wrong DLL
  dllNotFound = 5,
  /// Out of memory
  outOfMemory = 6,
  /// Feature not implemented
  notImplemented = 7,
  /// Other error
  unknownError = 8,
  /// Player not initialized
  nullPointer = 9,
  /// Audio sound hash is not found
  soundHashNotFound = 10,
  /// Player not initialized
  backendNotInited = 11,
  /// Filter not found
  filterNotFound = 12,
  /// Asking for wave and FFT is not enabled
  visualizationNotEnabled = 13,
  /// The maximum number of filters has been reached (default is 8).
  maxNumberOfFiltersReached = 14,
  /// The filter has already been added.
  filterAlreadyAdded = 15,
  /// Player already inited.
  playerAlreadyInited = 16,
  /// Audio handle is not found.
  soundHandleNotFound = 17,
  /// Error getting filter parameter.
  filterParameterGetError = 18,
  /// No playback devices were found.
  noPlaybackDevicesFound = 19,
  /// Trying to add PCM data but the buffer is full or not large
  /// enough for the needed PCM data. Try increasing the buffer size.
  pcmBufferFull = 20,
  /// Given hash doesn't belong to a buffer stream.
  hashIsNotABufferStream = 21,
  /// Trying to add PCM data but the stream is marked to be ended
  /// already, by the user or when the stream reached its maximum
  /// capacity, in this case the stream is automatically marked to be ended.
  streamEndedAlready = 22,
  /// Failed to create Opus decoder.
  failedToCreateOpusDecoder = 23,
  /// Failed to decode Opus packet.
  failedToDecodeOpusPacket = 24,
  /// A BufferStream using `release` buffer type can be played only once.
  bufferStreamCanBePlayedOnlyOnce = 25,
  /// The maximum number of active voices has been reached.
  maxActiveVoiceCountReached = 26,
  /// Trying to get time consumed from wrong buffer type.
  wrongBufferTypeToAskForTimeConsumed = 27,
  /// Buffer stream with released buffer type, cannot be seeked.
  bufferStreamWithReleasedBufferTypeCannotBeSeeked = 28,
  /// Audio format not supported.
  audioFormatNotSupported = 29,
  /// Xiph libraries not found.
  xiphLibsNotFound = 30,
  /// Bus ID not found.
  busIdNotFound = 31,
  /// Given hash doesn't belong to a pull buffer stream.
  hashIsNotAPullBufferStream = 32,
  /// The pull buffer stream is in an invalid state for this operation.
  invalidPullBufferState = 33,
  /// The output audio device could not be started or resumed.
  audioDeviceFailedToStart = 34,
  /// SoLoud didn't return a valid voice handle when starting the playback.
  failedToStartPlayback = 35,
  /// Given hash doesn't belong to a real-time PCM stream.
  hashIsNotARealtimeStream = 36,
  // fork: The selected hardware input is no longer present.
  captureDeviceNotFound = 37,
} PlayerErrors_t;

// fork: the voice-group start result (src/fork/player_voice_group.cpp).

/// Result of atomically scheduling a prepared voice group.
typedef enum VoiceGroupStartResult {
  voiceGroupStartSuccess = 0,
  voiceGroupStartBackendNotInitialized = 1,
  voiceGroupStartInvalidInput = 2,
  voiceGroupStartInvalidGroup = 3,
  voiceGroupStartMemberCountMismatch = 4,
  voiceGroupStartInvalidMain = 5,
  voiceGroupStartInvalidMember = 6,
  voiceGroupStartMemberNotPaused = 7,
  voiceGroupStartDeadlineReached = 8,
} VoiceGroupStartResult_t;

// fork: capture pause and resume (src/capture/capture_session.cpp). Same
// order as CaptureControlResult in lib/src/fork/fork_enums.dart.

/// Result of pausing or resuming the capture session.
typedef enum CaptureControlResult {
  /// Done.
  captureControlOk = 0,
  /// The audio engine is not initialized.
  captureControlBackendNotInitialized = 1,
  /// A required output pointer is null.
  captureControlNullPointer = 2,
  /// No capture session is recording.
  captureControlNotRecording = 3,
  /// Pause was called while the session is already paused.
  captureControlAlreadyPaused = 4,
  /// Resume was called while the session is not paused.
  captureControlNotPaused = 5,
  /// The input device would not start again. The session stays paused with
  /// its files open; resume can be tried again, or the take stopped.
  captureControlDeviceFailed = 6,
  /// This platform has no native capture (web).
  captureControlNotImplemented = 7,
  captureControlInvalidParameter = 8,
} CaptureControlResult_t;

// fork: the per-voice state of getPlaybackAnchors
// (src/fork/player_playback_anchor.cpp). Same order as SoLoud's
// PlaybackAnchorState and lib/src/fork/playback_anchor.dart.

/// Whether a playback anchor can be used.
typedef enum PlaybackAnchorState {
  /// The anchor is exact.
  playbackAnchorOk = 0,
  /// The anchor is exact and includes a pending start delay.
  playbackAnchorDelayed = 1,
  /// The voice is paused; every value except the anchor time is valid.
  playbackAnchorPaused = 2,
  /// The voice will not be mixed in the next pass.
  playbackAnchorNotPlaying = 3,
  /// Not a live voice handle, or a broken bus chain.
  playbackAnchorNotFound = 4,
  /// Render-ahead is on, so the mix is not heard when it is computed.
  playbackAnchorRenderAhead = 5,
  /// The engine cannot say exactly which frame is heard.
  playbackAnchorInexact = 6,
  /// This platform does not report anchors (web).
  playbackAnchorUnsupported = 7,
} PlaybackAnchorState_t;

// fork: loaded-source loudness (src/fork/loaded_source_loudness.cpp).

/// Result of reading or measuring the PCM a loaded sound keeps in memory.
typedef enum LoadedSourceLoudnessStatus {
  /// Done: every output was written.
  loadedSourceLoudnessOk = 0,
  /// The engine or the source was in use: nothing was written. Retry later.
  loadedSourceLoudnessBusy = 1,
  /// The sound keeps no complete mono or stereo float PCM in memory, or the
  /// engine is not initialized.
  loadedSourceLoudnessUnsupported = 2,
  /// The sound was disposed, replaced or reset since its info was read.
  loadedSourceLoudnessSourceChanged = 3,
  /// A null pointer, an unknown hash or a step outside the rules.
  loadedSourceLoudnessInvalidArgument = 4,
} LoadedSourceLoudnessStatus_t;

/// Possible read sample errors
typedef enum ReadSamplesErrors {
  /// No error
  readSamplesNoError = 0,
  /// Initialization failed. Probably an unsupported format.
  noBackend,
  /// Failed to retrieve decoder data format.
  failedToGetDataFormat,
  /// Failed to seek audio data.
  failedToSeekPcm,
  /// Failed to read PCM frames.
  failedToReadPcmFrames
} ReadSamplesErrors_t;

typedef enum PlayerStateEvents {
  event_started = 0,
  event_stopped,
  event_rerouted,
  event_interruption_began,
  event_interruption_ended,
  event_unlocked,
  /// An automatic output-device start failed, after the backend had already
  /// rebuilt the device and retried. Emitted by the lifecycle scheduler, not by
  /// the OS, so unlike the notifications above it is reliable on every backend.
  ///
  /// WARNING: Keep in sync with `PlayerStateNotification` in
  /// `lib/src/enums.dart`; the Dart side indexes this by ordinal.
  event_audio_device_start_failed,
} PlayerEvents_t;

/// The state of the audio output device.
///
/// The values mirror miniaudio's `ma_device_state` so they can be returned
/// directly from the backend without translation.
///
/// WARNING: Keep these in sync with `lib/src/enums.dart`.
/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum AudioDeviceState {
  /// The device is uninitialized. Also returned before the engine is
  /// initialized or after it has been deinitialized.
  audioDeviceUninitialized = 0,
  /// The device is stopped. This is the device's default state right after
  /// initialization.
  audioDeviceStopped = 1,
  /// The device is started and is requesting and/or delivering audio data.
  audioDeviceStarted = 2,
  /// The device is transitioning from a stopped state to a started state.
  audioDeviceStarting = 3,
  /// The device is transitioning from a started state to a stopped state.
  audioDeviceStopping = 4,
} AudioDeviceState_t;

typedef enum SoundType {
  // using Soloud::wav
  TYPE_WAV,
  // using Soloud::wavStream
  TYPE_WAVSTREAM,
  // this sound is a waveform
  TYPE_SYNTH,
  // this sound is a streaming buffer
  TYPE_BUFFER_STREAM,
  // this sound is a text to speech
  TYPE_TEXT_TO_SPEECH,
  // this sound is a pull-based streaming buffer
  TYPE_PULL_BUFFER_STREAM,
  // this sound is a lock-free real-time PCM stream
  TYPE_REALTIME_STREAM,
  // this sound is a custom DSP audio source callback
  TYPE_CUSTOM_SOURCE,
  // an M4A/MP4 file streamed from disk (NativeStream)
  TYPE_NATIVE_STREAM
} SoundType_t;

/// WARNING: Keep these in sync with `FilterType` in
/// `lib/src/filters/filters.dart`. Append new filters at the end only: the
/// values are passed over the ABI as plain integers.
///
/// In C++ the underlying type is fixed, so any integer Dart passes is a
/// valid value of the type and the exports can range-check it (converting an
/// out-of-range integer to an enum without a fixed type is undefined).
typedef enum FilterType
#ifdef __cplusplus
    : int
#endif
{
  BiquadResonantFilter,
  EchoFilter,
  LofiFilter,
  FlangerFilter,
  BassboostFilter,
  WaveShaperFilter,
  RobotizeFilter,
  FreeverbFilter,
  PitchShiftFilter,
  LimiterFilter,
  CompressorFilter,
  ParametricEQFilter,
  AmplitudeModulatorFilter,
  CustomFilter,
  ClassicalLevelerFilter
  // fork: ClassicalLevelerFilter, the fork's leveler filter.
} FilterType_t;

/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum BufferType {
  PCM_F32LE = 0,
  PCM_S8 = 1,
  PCM_S16LE = 2,
  PCM_S32LE = 3,
  AUTO = 4,
  PCM_F32LE_PLANAR = 5,
} BufferType_t;

/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum MixerOutputFormat {
  MIXER_OUTPUT_PCM_F32LE = 0,
  MIXER_OUTPUT_PCM_S8 = 1,
  MIXER_OUTPUT_PCM_S16LE = 2,
  MIXER_OUTPUT_PCM_S32LE = 3,
  MIXER_OUTPUT_OPUS = 4,
  MIXER_OUTPUT_VORBIS = 5,
  MIXER_OUTPUT_FLAC = 6,
  MIXER_OUTPUT_WAV = 7,
} MixerOutputFormat_t;

typedef struct PCMformat {
  unsigned int sampleRate;
  unsigned int channels;
  unsigned int bytesPerSample;
  enum BufferType dataType;
} PCMformat;

// callback to tell dart that we are buffering/unbuffering
typedef void (*dartOnBufferingCallback_t)(bool isBuffering, unsigned int handle,
                                          double time);

// callback to tell dart that more encoded data is needed
typedef void (*dartOnMoreDataIsNeededCallback_t)(uint64_t offset);

// callback to tell dart the total audio duration of a pull-buffer stream
typedef void (*dartOnAudioDurationCallback_t)(double duration);

// callback handing dart a chunk of captured mixer output. Declared here rather
// than in bindings.cpp so `bindings.h` -- the ffigen entry point -- can name
// it in the exports that take one.
typedef void (*dartMixerOutputDataCallback_t)(unsigned char *data,
                                              uint64_t length);

/// Synchronous audio-thread callback for a custom DSP AudioSource.
typedef unsigned int (*SoLoudSourceDspCallback_t)(
    float *aBuffer,
    unsigned int aSamplesToRead,
    unsigned int aBufferSize,
    unsigned int aChannels,
    float aSamplerate,
    double aStreamTime,
    double aStreamPosition,
    uint32_t *aOutHasEnded,
    void *aUserData);

/// Optional lifecycle callback invoked when a CustomAudioSource voice instance
/// is created (`aIsCreated == 1`) or destroyed (`aIsCreated == 0`).
typedef void (*SoLoudSourceInstanceLifecycleCallback_t)(
    uint32_t aIsCreated,
    unsigned int aPlayIndex,
    void *aUserData);

/// Synchronous audio-thread callback for a custom DSP Filter.
typedef void (*SoLoudFilterDspCallback_t)(
    float *aBuffer,
    unsigned int aSamples,
    unsigned int aBufferSize,
    unsigned int aChannels,
    float aSamplerate,
    double aTime,
    const float *aParams,
    uint64_t aParamChangedMask,
    unsigned int aParamCount,
    void *aUserData);

/// The kind of visualization data to acquire.
///
/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum VisualizationKind {
  VISUALIZATION_WAVE = 0,
  VISUALIZATION_FFT = 1,
  VISUALIZATION_WAVE_AND_FFT = 2,
} VisualizationKind_t;

// Channel selection constants for visualization:
#define VISUALIZATION_CHANNEL_MERGED -1
#define VISUALIZATION_CHANNEL_ALL -2

// Callback handing dart one visualization packet (wave and/or FFT) of
// [sourceId]: 0 for the engine output, otherwise the id of the mixing bus.
//
// [data] holds [channelCount] wave windows of [waveSamples] floats, followed by
// [channelCount] FFT windows of [fftSamples] floats; a count is 0 when its kind
// is not computed. On native the packet is a malloc'd copy, because the listener
// runs later on the Dart event loop, after the analyzer has moved on. The Dart
// side hands it back to visualizationPacketDone() once it has read it, which
// frees it and lets [sourceId] send its next packet.
typedef void (*dartVisualizationCallback_t)(
    int32_t sourceId,
    int32_t channelCount,
    float *data,
    int32_t waveSamples,
    int32_t fftSamples);

/// Linux audio backends.
///
/// WARNING: Keep these in sync with `lib/src/enums.dart`.
typedef enum LinuxAudioBackend {
  /// Let miniaudio choose the default backend (ALSA first, then PulseAudio, then JACK).
  linuxBackendAuto = 0,
  /// Advanced Linux Sound Architecture
  linuxBackendAlsa = 1,
  /// PulseAudio sound server
  linuxBackendPulseAudio = 2,
  /// JACK Audio Connection Kit
  linuxBackendJack = 3,
} LinuxAudioBackend_t;

/// Callback invoked when the user turns a knob inside the native VST3 GUI
/// editor window (`IComponentHandler::performEdit`).
typedef void (*dartVst3ParameterEditCallback_t)(
    int pluginHandle,
    unsigned int paramId,
    double normalizedValue);

/// Callback invoked when a VST3 plugin calls `IComponentHandler::restartComponent`
/// to notify the host that parameters, titles, latency, or buses have changed.
typedef void (*dartVst3RestartComponentCallback_t)(
    int pluginHandle,
    int flags);

// fork: the CLAP host enums (src/clap/), to the end of the file.

/// Event types soloud_clapDrainEvents() reports.
///
/// WARNING: Keep these in sync with `HostEventType` in
/// `src/clap/clap_instance.h` and `ClapHostEventType` in `lib/src/enums.dart`.
typedef enum ClapHostEventType {
  /// The plugin changed [paramId] to [value] (plain). Flag bit 0: dontRecord.
  clapEventParamValue = 1,
  /// The user started a gesture on [paramId].
  clapEventParamGestureBegin = 2,
  /// The user ended a gesture on [paramId].
  clapEventParamGestureEnd = 3,
  /// Events were lost. Flags: bit 0 the ring overflowed, bit 1 the parameter
  /// list was reset. Re-read every parameter value.
  clapEventResync = 4,
  /// The plugin rescanned its parameters; flags are the CLAP rescan flags.
  clapEventParamsRescan = 5,
  /// soloud_clapGetLatencySamples() changed.
  clapEventLatencyChanged = 6,
  /// The plugin restarted (deactivate + activate) and is processing again.
  clapEventRestarted = 7,
  /// A requested restart failed: the plugin no longer processes.
  clapEventRestartFailed = 8,
  /// The plugin's state changed and is worth saving.
  clapEventStateDirty = 9,
  /// The plugin's editor window was closed (Phase 4b).
  clapEventEditorClosed = 10,
  /// An instrument ended a note (Phase 5b). [paramId] is the note id
  /// (0xffffffff: none), [value] the key, flags the port index (high 16 bits)
  /// and the channel (low 16 bits), each 0xffff for a wildcard.
  clapEventNoteEnd = 11,
} ClapHostEventType_t;

/// The note dialect soloud_clapGetNoteDialect() reports.
///
/// WARNING: Keep these in sync with `NoteDialect` in
/// `src/clap/clap_instance.h` and `ClapNoteDialect` in `lib/src/enums.dart`.
typedef enum ClapNoteDialect {
  /// No note port this host speaks: soloud_clapSendNote() fails.
  clapNoteDialectNone = 0,
  /// CLAP note events.
  clapNoteDialectClap = 1,
  /// MIDI 1.0 messages.
  clapNoteDialectMidi = 2,
} ClapNoteDialect_t;

#endif // ENUMS_H