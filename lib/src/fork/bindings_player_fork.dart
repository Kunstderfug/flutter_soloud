// fork: GPhil's additions to the abstract bindings: native capture, the
// domain idle stop, atomic voice-group start and handoff, playback anchors
// and the loaded-source loudness measurement. FlutterSoLoudFfi gets them from
// fork/bindings_ffi_fork.dart and FlutterSoLoudWeb from
// fork/bindings_player_web_fork.dart. See FORK_MAINTENANCE.md.
part of '../bindings/bindings_player.dart';

/// The fork's members of [FlutterSoLoud].
mixin _FlutterSoLoudForkApi {
  /// Native simultaneous capture in lane order.
  List<SoLoudCaptureStartResult> startCaptureMultiV4(
    List<SoLoudCaptureLane> lanes,
    int sampleRate,
    int bufferSizeFrames,
    int captureDeviceID,
    String expectedDeviceUid,
    int wavBitsPerSample,
    SoLoudCaptureMirrorFormat mirrorFormat,
    int mirrorBitsPerSample,
    int mirrorBitrate, {
    required bool listenOnly,
  });

  /// Native simultaneous capture in lane order.
  ({CaptureControlResult result, List<SoLoudCapturePauseResult>? info})
  pauseCaptureMultiV4();

  /// Native simultaneous capture in lane order.
  SoLoudCaptureMultiStopResult stopCaptureMultiV4(
    List<String> paths,
    List<String?> mirrorPaths,
  );

  /// Native simultaneous capture in lane order.
  List<SoLoudCaptureLevelSnapshot> getCaptureLevelSnapshotsMultiV4();

  /// Native simultaneous capture in lane order.
  List<SoLoudCaptureHealth> getCaptureHealthMultiV4();

  /// Queue a domain-idle stop without waiting for native device operations.
  /// Returns false if busy, uninitialized, or the idle policy is indefinite.
  @mustBeOverridden
  bool requestAudioDeviceIdleStop();

  /// List available capture/input devices.
  List<CaptureDevice> listCaptureDevices();

  /// [listCaptureDevices] with each device's input channel count.
  @mustBeOverridden
  List<CaptureDevice> listCaptureDevicesV2();

  /// Lists native input widths up to 64 and device UIDs before or after init.
  @mustBeOverridden
  List<CaptureDevice> listCaptureDevicesV3();

  /// Atomically schedule every prepared member of [voiceGroupHandle] at one
  /// absolute [engineDeadline].
  VoiceGroupStartResult scheduleVoiceGroupStartAt(
    SoundHandle voiceGroupHandle,
    SoundHandle requiredMain,
    int expectedMemberCount,
    Duration engineDeadline,
  );

  /// Under one engine lock hold, fade every live voice of [outgoing] to a
  /// pause and release every paused voice of [incoming], both over [fade].
  /// Any error but [PlayerErrors.noError] means that nothing changed.
  @mustBeOverridden
  PlayerErrors handoffVoiceGroups(
    List<SoundHandle> outgoing,
    List<SoundHandle> incoming,
    Duration fade,
  );

  /// Under one engine lock hold, where each voice in [handles] (1 to 64 of
  /// them) hears its next unread source frame. The web reports every voice as
  /// [PlaybackAnchorState.unsupported].
  @mustBeOverridden
  ({PlayerErrors error, PlaybackAnchors? result}) getPlaybackAnchors(
    List<SoundHandle> handles,
  );

  /// `seek` with a double time in seconds, so a far position lands on its
  /// exact source frame. The web falls back to `seek`'s precision.
  @mustBeOverridden
  PlayerErrors seekPrecise(SoundHandle handle, double seconds);

  /// Positions a native voice at a source frame.
  @mustBeOverridden
  PlayerErrors seekFrame(SoundHandle handle, int frame);

  /// Gives the voice [handle] an envelope, or replaces the one it has.
  /// [PlayerErrors.invalidParameter] for values out of range and for a voice
  /// group, [PlayerErrors.soundHandleNotFound] for a handle that plays
  /// nothing.
  @mustBeOverridden
  PlayerErrors setVoiceEnvelope(SoundHandle handle, VoiceEnvelope envelope);

  /// Takes the envelope of the voice [handle] away.
  @mustBeOverridden
  PlayerErrors clearVoiceEnvelope(SoundHandle handle);

  /// Silence between the loop end and the loop start of [handle], a voice or
  /// a voice group, clamped to 0..5 s. The web does nothing.
  @mustBeOverridden
  PlayerErrors setLoopGap(SoundHandle handle, Duration gap);

  /// The identity and shape of the complete float PCM [soundHash] keeps in
  /// memory: a Wav's data, or a complete PRESERVED float buffer stream.
  ///
  /// `serialHi`/`serialLo` and `generationHi`/`generationLo` are the 32-bit
  /// halves of the load's serial and the stream's reset count, passed back
  /// unchanged to [measureLoadedSourceLoudness]. Every field but `status` is
  /// 0 unless `status` is [LoadedSourceLoudnessStatus.ok].
  ({
    LoadedSourceLoudnessStatus status,
    int serialHi,
    int serialLo,
    int generationHi,
    int generationLo,
    int sampleRate,
    int channels,
    int frameCount,
  })
  getLoadedSourcePcmInfo(SoundHash soundHash);

  /// Measures BS.1770 K-weighted channel-summed power per [binFrames] bin
  /// over [frameCount] frames from [startFrame] of the sound whose info
  /// returned [serialHi]..[generationLo].
  ///
  /// [filterState] holds the 8 doubles of filter state carried from the
  /// previous step (zeros for the first). On [LoadedSourceLoudnessStatus.ok]
  /// it is updated and the first `powersWritten` entries of [powers] are
  /// filled; on every other status neither is touched and `powersWritten` is
  /// 0. A step is at most 65536 frames, starts on a bin and covers whole bins
  /// unless it ends the sound.
  ({LoadedSourceLoudnessStatus status, int powersWritten})
  measureLoadedSourceLoudness(
    SoundHash soundHash, {
    required int serialHi,
    required int serialLo,
    required int generationHi,
    required int generationLo,
    required int startFrame,
    required int frameCount,
    required int binFrames,
    required Float64List filterState,
    required Float64List powers,
  });

  /// Start native miniaudio input capture to a WAV file.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureStartResult? result}) startCapture(
    String path,
    int sampleRate,
    int channels,
    int bufferSizeFrames,
    double inputGainDb,
    CaptureDevice? device,
    String? mirrorPath,
    SoLoudCaptureMirrorFormat mirrorFormat,
    int mirrorBitsPerSample,
  );

  /// Start native capture and a SoLoud voice from one command.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCapturePlaybackStartResult? result})
  startCaptureAndPlay(
    String path,
    SoundHash soundHash, {
    int busId = 0,
    int sampleRate = 48000,
    int channels = 2,
    int bufferSizeFrames = 256,
    double volume = 1,
    double pan = 0,
    Duration startAt = Duration.zero,
    bool looping = false,
    Duration loopingStartAt = Duration.zero,
    double inputGainDb = 0,
    CaptureDevice? device,
    String? mirrorPath,
    SoLoudCaptureMirrorFormat mirrorFormat = SoLoudCaptureMirrorFormat.none,
    int mirrorBitsPerSample = 0,
  });

  /// [startCapture] with the WAV and mirror formats spelled out.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureStartResult? result}) startCaptureV2(
    String path, {
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int wavBitsPerSample,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
    required int mirrorBitrate,
  });

  /// [startCaptureAndPlay] with the file formats of [startCaptureV2].
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCapturePlaybackStartResult? result})
  startCaptureAndPlayV2(
    String path,
    SoundHash soundHash, {
    required int busId,
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double volume,
    required double pan,
    required Duration startAt,
    required bool looping,
    required Duration loopingStartAt,
    required double inputGainDb,
    required CaptureDevice? device,
    required int wavBitsPerSample,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
    required int mirrorBitrate,
  });

  /// [startCapture] with the WAV and mirror formats spelled out.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureStartResult? result}) startCaptureV3(
    String path, {
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int inputChannelOffset,
    required String? expectedDeviceUid,
    required int wavBitsPerSample,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
    required int mirrorBitrate,
  });

  /// [startCaptureAndPlay] with the file formats of [startCaptureV3].
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCapturePlaybackStartResult? result})
  startCaptureAndPlayV3(
    String path,
    SoundHash soundHash, {
    required int busId,
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double volume,
    required double pan,
    required Duration startAt,
    required bool looping,
    required Duration loopingStartAt,
    required double inputGainDb,
    required CaptureDevice? device,
    required int inputChannelOffset,
    required String? expectedDeviceUid,
    required int wavBitsPerSample,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
    required int mirrorBitrate,
  });

  /// Open input without writing any files.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureStartResult? result})
  startCaptureListenV3({
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int inputChannelOffset,
    required String? expectedDeviceUid,
  });

  /// Stop the active native miniaudio capture session.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureStopResult? result}) stopCapture();

  /// Cancel capture and delete the partial WAV file.
  @mustBeOverridden
  PlayerErrors cancelCapture();

  /// Whether native miniaudio capture is currently recording.
  @mustBeOverridden
  bool isCaptureRecording();

  /// Same-clock snapshot from the active capture session.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureClockSnapshot? result})
  getCaptureClockSnapshot();

  /// Live input-level snapshot from the active capture session.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureLevelSnapshot? result})
  getCaptureLevelSnapshot();

  /// How the files of the active capture session are doing.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureHealth? result}) getCaptureHealth();

  /// Whether the input is monitored, the route generation to allow it for, and
  /// the output device that generation applies to.
  @mustBeOverridden
  ({PlayerErrors error, SoLoudCaptureMonitorState? result})
  getCaptureMonitorState();

  /// Turn monitoring off at once. Returns the new route generation, 0 on the
  /// web.
  @mustBeOverridden
  int revokeCaptureMonitor();

  /// Turn monitoring on for route generation [expectedGeneration], or off.
  @mustBeOverridden
  PlayerErrors setCaptureMonitor({
    required bool enabled,
    required double volume,
    required int expectedGeneration,
  });

  /// Input latency of the active capture session in seconds; 0 when nothing
  /// is recording or the back end does not report it.
  @mustBeOverridden
  ({PlayerErrors error, double seconds}) getCaptureInputLatency();

  /// Pause the active capture session. `info` is set only on
  /// [CaptureControlResult.ok].
  @mustBeOverridden
  ({CaptureControlResult result, SoLoudCapturePauseResult? info})
  pauseCapture();

  /// Resume the paused capture session. `info` is set only on
  /// [CaptureControlResult.ok].
  @mustBeOverridden
  ({CaptureControlResult result, SoLoudCaptureResumeResult? info})
  resumeCapture();
}
