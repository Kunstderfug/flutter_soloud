// fork: the code of GPhil's additions to `SoLoud`: native capture, the
// domain idle stop, atomic voice-group start and handoff, playback anchors,
// the loaded-source loudness measurement and the engine session counter.
// The public members, with their docs, are declared in soloud.dart (the block
// between `// fork: begin` and `// fork: end`) and forward here, so upstream
// merges touch only that block and the other `// fork:` hook lines.
// See FORK_MAINTENANCE.md.
part of '../soloud.dart';

// Keep in sync with kStudioMaxCaptureBufferFrames in capture_models.h.
const int _studioMaxCaptureBufferFrames = 65536;

/// The most handles one [SoLoud.getPlaybackAnchors] call takes; the same
/// limit as SoLoud's `PLAYBACK_ANCHOR_MAX_HANDLES`.
const int _maxPlaybackAnchorHandles = 64;

/// The most voices each side of [SoLoud.handoffVoiceGroups] takes; the same
/// limit as SoLoud's `VOICE_GROUP_HANDOFF_MAX_HANDLES`.
const int _maxVoiceGroupHandoffHandles = 64;

/// The state and code behind the fork's members of [SoLoud].
///
/// Library-private, so the package exports no new type, and it declares no
/// public member: the public API stays declared on [SoLoud] itself, which is
/// what `implements SoLoud` (mocks included) and dartdoc see.
mixin _SoLoudForkApi {
  /// The [SoLoud] this mixin is applied to: the fork code reaches the
  /// engine's private state through it.
  SoLoud get _soloud => this as SoLoud;

  /// Counts the engine teardowns of this isolate, including the one an
  /// `init` runs after a hot restart.
  int _engineSession = 0;

  /// Path of the active native miniaudio capture, if any.
  String? _capturePath;
  String? _captureMirrorPath;
  List<String> _capturePaths = const [];
  List<String?> _captureMirrorPaths = const [];

  void _clearCapturePaths() {
    _capturePath = null;
    _captureMirrorPath = null;
    _capturePaths = const [];
    _captureMirrorPaths = const [];
  }

  List<SoLoudCaptureStartResult> _forkStartMulti(
    List<SoLoudCaptureLane> lanes,
    int rate,
    int frames,
    CaptureDevice? device,
    String? uid,
    int bits,
    SoLoudCaptureMirrorFormat mirror,
    int mirrorBits,
    int bitrate, {
    required bool listenOnly,
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final id = device?.id ?? -1;
    final expected = uid ?? device?.deviceUid ?? '';
    Never invalid() =>
        throw SoLoudCppException.fromPlayerError(PlayerErrors.invalidParameter);
    if (lanes.isEmpty ||
        lanes.length > studioMaxCaptureLanes ||
        rate < 1 ||
        rate > 0xffffffff ||
        frames < 1 ||
        frames > _studioMaxCaptureBufferFrames ||
        id < -0x80000000 ||
        id > 0x7fffffff ||
        expected.contains('\x00') ||
        (bits != 24 && bits != 32) ||
        mirrorBits < 0 ||
        mirrorBits > 0xffffffff ||
        bitrate < 0 ||
        bitrate > 0xffffffff ||
        (mirror == SoLoudCaptureMirrorFormat.opus &&
            (bitrate < 6000 || bitrate > 510000))) {
      invalid();
    }
    final inputs = List<SoLoudCaptureLane>.of(lanes, growable: false);
    for (final lane in inputs) {
      final offset = lane.inputChannelOffset;
      final linear = math.pow(10.0, lane.inputGainDb / 20.0);
      if (offset < 0 ||
          offset >= studioMaxInputChannels ||
          (lane.channels != 1 && lane.channels != 2) ||
          (lane.channels == 2 && offset.isOdd) ||
          !lane.inputGainDb.isFinite ||
          !linear.isFinite ||
          linear > 3.4028234663852886e38 ||
          lane.path.contains('\x00') ||
          (lane.mirrorPath?.contains('\x00') ?? false) ||
          (!listenOnly &&
              (lane.path.isEmpty ||
                  (mirror != SoLoudCaptureMirrorFormat.none &&
                      (lane.mirrorPath ?? '').isEmpty)))) {
        invalid();
      }
    }
    final result = _soloud._controller.soLoudFFI.startCaptureMultiV4(
      inputs,
      rate,
      frames,
      id,
      expected,
      bits,
      mirror,
      mirrorBits,
      bitrate,
      listenOnly: listenOnly,
    );
    _clearCapturePaths();
    if (!listenOnly) {
      _capturePaths = [for (final r in result) r.path];
      _captureMirrorPaths = [
        for (final r in result)
          if (r.mirrorActive) r.mirrorPath else null,
      ];
      if (result.length == 1) {
        _capturePath = _capturePaths.single;
        _captureMirrorPath = _captureMirrorPaths.single;
      }
    }
    return result;
  }

  List<SoLoudCapturePauseResult> _forkPauseMulti() {
    final ret = _soloud._controller.soLoudFFI.pauseCaptureMultiV4();
    return _captureControlInfo(ret.result, ret.info, 'pauseCaptureMultiV4()');
  }

  SoLoudCaptureMultiStopResult _forkStopMulti() {
    final result = _soloud._controller.soLoudFFI.stopCaptureMultiV4(
      _capturePath == null ? _capturePaths : [_capturePath!],
      _capturePath == null ? _captureMirrorPaths : [_captureMirrorPath],
    );
    _clearCapturePaths();
    return result;
  }

  bool _forkRequestAudioDeviceIdleStop() {
    if (!_soloud.isInitialized) {
      return false;
    }
    return _soloud._controller.soLoudFFI.requestAudioDeviceIdleStop();
  }

  List<CaptureDevice> _forkListCaptureDevices() {
    return _soloud._controller.soLoudFFI.listCaptureDevices();
  }

  List<CaptureDevice> _forkListCaptureDevicesV2() {
    return _soloud._controller.soLoudFFI.listCaptureDevicesV2();
  }

  List<CaptureDevice> _forkListCaptureDevicesV3() {
    return _soloud._controller.soLoudFFI.listCaptureDevicesV3();
  }

  bool get _forkIsCaptureRecording =>
      _soloud._controller.soLoudFFI.isCaptureRecording();

  SoLoudCaptureStartResult _forkStartCapture(
    String path, {
    required int sampleRate,
    required Channels channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final ret = _soloud._controller.soLoudFFI.startCapture(
      path,
      sampleRate,
      channels.count,
      bufferSizeFrames,
      inputGainDb,
      device,
      mirrorPath,
      mirrorFormat,
      mirrorBitsPerSample,
    );
    _soloud._logPlayerError(ret.error, from: 'startCapture() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    _clearCapturePaths();
    _capturePath = path;
    final result = ret.result!;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  SoLoudCapturePlaybackStartResult _forkStartCaptureAndPlay(
    String path,
    AudioSource sound, {
    required int busId,
    required int sampleRate,
    required Channels channels,
    required int bufferSizeFrames,
    required double volume,
    required double pan,
    required Duration startAt,
    required bool looping,
    required Duration loopingStartAt,
    required double inputGainDb,
    required CaptureDevice? device,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final ret = _soloud._controller.soLoudFFI.startCaptureAndPlay(
      path,
      sound.soundHash,
      busId: busId,
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      volume: volume,
      pan: pan,
      startAt: startAt,
      looping: looping,
      loopingStartAt: loopingStartAt,
      inputGainDb: inputGainDb,
      device: device,
      mirrorPath: mirrorPath,
      mirrorFormat: mirrorFormat,
      mirrorBitsPerSample: mirrorBitsPerSample,
    );
    _soloud._logPlayerError(ret.error, from: 'startCaptureAndPlay() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }

    final result = ret.result!;
    _soloud._registerHandle(
      sound,
      SoundHandle(result.handle),
      from: 'startCaptureAndPlay()',
    );

    _clearCapturePaths();
    _capturePath = path;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  SoLoudCaptureStartResult _forkStartCaptureV2(
    String path, {
    required int sampleRate,
    required Channels channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int wavBitsPerSample,
    required String? mirrorPath,
    required SoLoudCaptureMirrorFormat mirrorFormat,
    required int mirrorBitsPerSample,
    required int mirrorBitrate,
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final ret = _soloud._controller.soLoudFFI.startCaptureV2(
      path,
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      inputGainDb: inputGainDb,
      device: device,
      wavBitsPerSample: wavBitsPerSample,
      mirrorPath: mirrorPath,
      mirrorFormat: mirrorFormat,
      mirrorBitsPerSample: mirrorBitsPerSample,
      mirrorBitrate: mirrorBitrate,
    );
    _soloud._logPlayerError(ret.error, from: 'startCaptureV2() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    _clearCapturePaths();
    _capturePath = path;
    final result = ret.result!;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  SoLoudCapturePlaybackStartResult _forkStartCaptureAndPlayV2(
    String path,
    AudioSource sound, {
    required int busId,
    required int sampleRate,
    required Channels channels,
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
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final ret = _soloud._controller.soLoudFFI.startCaptureAndPlayV2(
      path,
      sound.soundHash,
      busId: busId,
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      volume: volume,
      pan: pan,
      startAt: startAt,
      looping: looping,
      loopingStartAt: loopingStartAt,
      inputGainDb: inputGainDb,
      device: device,
      wavBitsPerSample: wavBitsPerSample,
      mirrorPath: mirrorPath,
      mirrorFormat: mirrorFormat,
      mirrorBitsPerSample: mirrorBitsPerSample,
      mirrorBitrate: mirrorBitrate,
    );
    _soloud._logPlayerError(ret.error, from: 'startCaptureAndPlayV2() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }

    final result = ret.result!;
    _soloud._registerHandle(
      sound,
      SoundHandle(result.handle),
      from: 'startCaptureAndPlayV2()',
    );

    _clearCapturePaths();
    _capturePath = path;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  // Guard against truncation to the native ABI before it can select a
  // different channel or turn a negative frame count into a huge allocation.
  void _checkCaptureRoute(int rate, int frames, int offset, String? uid) {
    if (rate <= 0 ||
        rate > 0xffffffff ||
        frames <= 0 ||
        frames > _studioMaxCaptureBufferFrames ||
        offset < -1 ||
        offset >= studioMaxInputChannels ||
        (uid?.contains('\x00') ?? false)) {
      throw SoLoudCppException.fromPlayerError(PlayerErrors.invalidParameter);
    }
  }

  SoLoudCaptureStartResult _forkStartCaptureV3(
    String path, {
    required int sampleRate,
    required Channels channels,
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
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    _checkCaptureRoute(
      sampleRate,
      bufferSizeFrames,
      inputChannelOffset,
      expectedDeviceUid,
    );
    final ret = _soloud._controller.soLoudFFI.startCaptureV3(
      path,
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      inputGainDb: inputGainDb,
      device: device,
      inputChannelOffset: inputChannelOffset,
      expectedDeviceUid: expectedDeviceUid,
      wavBitsPerSample: wavBitsPerSample,
      mirrorPath: mirrorPath,
      mirrorFormat: mirrorFormat,
      mirrorBitsPerSample: mirrorBitsPerSample,
      mirrorBitrate: mirrorBitrate,
    );
    _soloud._logPlayerError(ret.error, from: 'startCaptureV3() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    _clearCapturePaths();
    _capturePath = path;
    final result = ret.result!;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  SoLoudCapturePlaybackStartResult _forkStartCaptureAndPlayV3(
    String path,
    AudioSource sound, {
    required int busId,
    required int sampleRate,
    required Channels channels,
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
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    _checkCaptureRoute(
      sampleRate,
      bufferSizeFrames,
      inputChannelOffset,
      expectedDeviceUid,
    );
    final ret = _soloud._controller.soLoudFFI.startCaptureAndPlayV3(
      path,
      sound.soundHash,
      busId: busId,
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      volume: volume,
      pan: pan,
      startAt: startAt,
      looping: looping,
      loopingStartAt: loopingStartAt,
      inputGainDb: inputGainDb,
      device: device,
      inputChannelOffset: inputChannelOffset,
      expectedDeviceUid: expectedDeviceUid,
      wavBitsPerSample: wavBitsPerSample,
      mirrorPath: mirrorPath,
      mirrorFormat: mirrorFormat,
      mirrorBitsPerSample: mirrorBitsPerSample,
      mirrorBitrate: mirrorBitrate,
    );
    _soloud._logPlayerError(ret.error, from: 'startCaptureAndPlayV3() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }

    final result = ret.result!;
    _soloud._registerHandle(
      sound,
      SoundHandle(result.handle),
      from: 'startCaptureAndPlayV3()',
    );

    _clearCapturePaths();
    _capturePath = path;
    _captureMirrorPath = result.mirrorActive ? mirrorPath : null;
    return result;
  }

  SoLoudCaptureStartResult _forkStartCaptureListenV3({
    required int sampleRate,
    required Channels channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int inputChannelOffset,
    required String? expectedDeviceUid,
  }) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    _checkCaptureRoute(
      sampleRate,
      bufferSizeFrames,
      inputChannelOffset,
      expectedDeviceUid,
    );
    final ret = _soloud._controller.soLoudFFI.startCaptureListenV3(
      sampleRate: sampleRate,
      channels: channels.count,
      bufferSizeFrames: bufferSizeFrames,
      inputGainDb: inputGainDb,
      device: device,
      inputChannelOffset: inputChannelOffset,
      expectedDeviceUid: expectedDeviceUid,
    );
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    _clearCapturePaths();
    return ret.result!;
  }

  SoLoudCaptureStopResult _forkStopCapture() {
    final ret = _soloud._controller.soLoudFFI.stopCapture();
    _soloud._logPlayerError(ret.error, from: 'stopCapture() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    final result = ret.result!;
    final path = _capturePath ?? result.path;
    final mirrorPath = _captureMirrorPath ?? result.mirrorPath;
    _clearCapturePaths();
    return SoLoudCaptureStopResult(
      path: path,
      sampleRate: result.sampleRate,
      channels: result.channels,
      frameCount: result.frameCount,
      duration: result.duration,
      sessionStartHostTimeNanos: result.sessionStartHostTimeNanos,
      captureStartHostTimeNanos: result.captureStartHostTimeNanos,
      firstInputBufferHostTimeNanos: result.firstInputBufferHostTimeNanos,
      firstInputBufferFrameIndex: result.firstInputBufferFrameIndex,
      captureStopHostTimeNanos: result.captureStopHostTimeNanos,
      mirrorPath: mirrorPath,
      mirrorFormat: result.mirrorFormat,
      mirrorSucceeded: result.mirrorSucceeded,
      mirrorFrameCount: result.mirrorFrameCount,
      writerOverflowFrames: result.writerOverflowFrames,
      writerSilenceFrames: result.writerSilenceFrames,
      writerFailed: result.writerFailed,
    );
  }

  void _forkCancelCapture() {
    final ret = _soloud._controller.soLoudFFI.cancelCapture();
    _soloud._logPlayerError(ret, from: 'cancelCapture() result');
    if (ret != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(ret);
    }
    _clearCapturePaths();
  }

  SoLoudCaptureClockSnapshot _forkCaptureClockSnapshot() {
    final ret = _soloud._controller.soLoudFFI.getCaptureClockSnapshot();
    _soloud._logPlayerError(ret.error, from: 'captureClockSnapshot() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    return ret.result!;
  }

  SoLoudCaptureLevelSnapshot _forkCaptureLevelSnapshot() {
    final ret = _soloud._controller.soLoudFFI.getCaptureLevelSnapshot();
    _soloud._logPlayerError(ret.error, from: 'captureLevelSnapshot() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    return ret.result!;
  }

  SoLoudCaptureHealth _forkCaptureHealth() {
    final ret = _soloud._controller.soLoudFFI.getCaptureHealth();
    _soloud._logPlayerError(ret.error, from: 'captureHealth() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    return ret.result!;
  }

  SoLoudCaptureMonitorState _forkCaptureMonitorState() {
    final ret = _soloud._controller.soLoudFFI.getCaptureMonitorState();
    _soloud._logPlayerError(ret.error, from: 'captureMonitorState() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    return ret.result!;
  }

  void _forkSetCaptureMonitor({
    required bool enabled,
    required double volume,
    required int routeGeneration,
  }) {
    final error = _soloud._controller.soLoudFFI.setCaptureMonitor(
      enabled: enabled,
      volume: volume,
      expectedGeneration: routeGeneration,
    );
    _soloud._logPlayerError(error, from: 'setCaptureMonitor() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  int _forkRevokeCaptureMonitor() =>
      _soloud._controller.soLoudFFI.revokeCaptureMonitor();

  Duration? _forkCaptureInputLatency() {
    final ret = _soloud._controller.soLoudFFI.getCaptureInputLatency();
    // Not built for this platform, or no engine (so nothing recording):
    // null, as when the platform does not report it.
    if (ret.error != PlayerErrors.notImplemented &&
        ret.error != PlayerErrors.backendNotInited) {
      _soloud._logPlayerError(ret.error, from: 'captureInputLatency() result');
    }
    if (ret.error != PlayerErrors.noError ||
        !ret.seconds.isFinite ||
        ret.seconds <= 0) {
      return null;
    }
    return Duration(microseconds: (ret.seconds * 1e6).round());
  }

  SoLoudCapturePauseResult _forkPauseCapture() {
    final ret = _soloud._controller.soLoudFFI.pauseCapture();
    return _captureControlInfo(ret.result, ret.info, 'pauseCapture()');
  }

  SoLoudCaptureResumeResult _forkResumeCapture() {
    final ret = _soloud._controller.soLoudFFI.resumeCapture();
    return _captureControlInfo(ret.result, ret.info, 'resumeCapture()');
  }

  /// Returns [info] on [CaptureControlResult.ok]; otherwise throws the
  /// exception the other capture calls throw for the same cause, or
  /// [SoLoudCaptureControlException] for a wrong state or a device failure.
  T _captureControlInfo<T>(CaptureControlResult result, T? info, String from) {
    if (result == CaptureControlResult.ok && info != null) {
      return info;
    }
    SoLoud._log.severe(() => '$from: $result');
    throw switch (result) {
      CaptureControlResult.backendNotInitialized =>
        SoLoudCppException.fromPlayerError(PlayerErrors.backendNotInited),
      CaptureControlResult.nullPointer => SoLoudCppException.fromPlayerError(
        PlayerErrors.nullPointer,
      ),
      CaptureControlResult.notImplemented => SoLoudCppException.fromPlayerError(
        PlayerErrors.notImplemented,
      ),
      _ => SoLoudCaptureControlException(result),
    };
  }

  VoiceGroupStartResult _forkScheduleVoiceGroupStartAt(
    SoundHandle voiceGroupHandle,
    SoundHandle requiredMain,
    int expectedMemberCount,
    Duration engineDeadline,
  ) {
    return _soloud._controller.soLoudFFI.scheduleVoiceGroupStartAt(
      voiceGroupHandle,
      requiredMain,
      expectedMemberCount,
      engineDeadline,
    );
  }

  void _forkHandoffVoiceGroups(
    List<SoundHandle> outgoing,
    List<SoundHandle> incoming,
    Duration fade,
  ) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final seen = <SoundHandle>{};
    void check(List<SoundHandle> handles, String name) {
      if (handles.isEmpty || handles.length > _maxVoiceGroupHandoffHandles) {
        throw ArgumentError.value(
          handles.length,
          '$name.length',
          'Must be 1 to $_maxVoiceGroupHandoffHandles',
        );
      }
      for (final handle in handles) {
        if (!seen.add(handle)) {
          throw ArgumentError.value(
            handle,
            name,
            'A voice can be listed only once, on one side',
          );
        }
      }
    }

    check(outgoing, 'outgoing');
    check(incoming, 'incoming');
    if (fade.isNegative) {
      throw ArgumentError.value(fade, 'fade', 'Must not be negative');
    }
    final error = _soloud._controller.soLoudFFI.handoffVoiceGroups(
      outgoing,
      incoming,
      fade,
    );
    _soloud._logPlayerError(error, from: 'handoffVoiceGroups() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  PlaybackAnchors _forkGetPlaybackAnchors(List<SoundHandle> handles) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final ffi = _soloud._controller.soLoudFFI;
    if (handles.isEmpty) {
      return PlaybackAnchors(
        engineTimeSeconds: ffi.getEngineTime().toDouble(),
        anchors: const [],
      );
    }
    if (handles.length > _maxPlaybackAnchorHandles) {
      throw ArgumentError.value(
        handles.length,
        'handles.length',
        'At most $_maxPlaybackAnchorHandles handles per call',
      );
    }
    final ret = ffi.getPlaybackAnchors(handles);
    _soloud._logPlayerError(ret.error, from: 'getPlaybackAnchors() result');
    if (ret.error != PlayerErrors.noError || ret.result == null) {
      throw SoLoudCppException.fromPlayerError(ret.error);
    }
    return ret.result!;
  }

  void _forkSeekPrecise(SoundHandle handle, double seconds) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    if (!seconds.isFinite) {
      throw ArgumentError.value(seconds, 'seconds', 'Must be finite');
    }
    final error = _soloud._controller.soLoudFFI.seekPrecise(
      handle,
      seconds < 0 ? 0 : seconds,
    );
    _soloud._logPlayerError(error, from: 'seekPrecise() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  void _forkSeekFrame(SoundHandle handle, int frame) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    if (frame < 0) {
      throw RangeError.value(frame, 'frame', 'Must be non-negative');
    }
    final error = _soloud._controller.soLoudFFI.seekFrame(handle, frame);
    _soloud._logPlayerError(error, from: 'seekFrame() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  void _forkSetVoiceEnvelope(SoundHandle handle, VoiceEnvelope envelope) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final gain = envelope.clipGain;
    if (!gain.isFinite || gain < 0) {
      throw ArgumentError.value(
        gain,
        'envelope.clipGain',
        'Must be finite and not negative',
      );
    }
    for (final (length, name) in [
      (envelope.fadeInLengthFrames, 'fadeInLengthFrames'),
      (envelope.fadeOutLengthFrames, 'fadeOutLengthFrames'),
      (envelope.boundaryInLengthFrames, 'boundaryInLengthFrames'),
      (envelope.boundaryOutLengthFrames, 'boundaryOutLengthFrames'),
    ]) {
      if (length < 0) {
        throw ArgumentError.value(
          length,
          'envelope.$name',
          'Must not be negative',
        );
      }
    }
    final error = _soloud._controller.soLoudFFI.setVoiceEnvelope(
      handle,
      envelope,
    );
    _soloud._logPlayerError(error, from: 'setVoiceEnvelope() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  void _forkClearVoiceEnvelope(SoundHandle handle) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final error = _soloud._controller.soLoudFFI.clearVoiceEnvelope(handle);
    _soloud._logPlayerError(error, from: 'clearVoiceEnvelope() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  void _forkSetLoopGap(SoundHandle handle, Duration gap) {
    if (!_soloud.isInitialized) {
      throw const SoLoudNotInitializedException();
    }
    final error = _soloud._controller.soLoudFFI.setLoopGap(
      handle,
      gap < Duration.zero
          ? Duration.zero
          : gap > _maxLoopGap
          ? _maxLoopGap
          : gap,
    );
    _soloud._logPlayerError(error, from: 'setLoopGap() result');
    if (error != PlayerErrors.noError) {
      throw SoLoudCppException.fromPlayerError(error);
    }
  }

  static const _maxLoopGap = Duration(seconds: 5);

  Future<LoadedSourceLoudness> _forkMeasureLoadedSourceLoudness(
    AudioSource source, {
    required bool Function()? isCancelled,
    required void Function(Duration elapsed)? onStepMeasured,
    required Duration timeLimit,
  }) {
    final soloud = _soloud;
    if (!soloud.isInitialized) {
      return Future.value(
        LoadedSourceLoudness.failed(LoadedSourceLoudnessOutcome.unsupported),
      );
    }
    final session = _engineSession;
    final hash = source.soundHash;
    final bindings = soloud._controller.soLoudFFI;
    return runLoadedSourceLoudness(
      isLive: () => loadedSourceIsLive(
        engineInitialized: soloud.isInitialized,
        sameEngineSession: _engineSession == session,
        registered: soloud._activeSounds[hash],
        source: source,
      ),
      isCancelled: isCancelled,
      onStep: onStepMeasured,
      timeLimit: timeLimit,
      readInfo: () => bindings.getLoadedSourcePcmInfo(hash),
      measureStep: (info, startFrame, frameCount, binFrames, state, powers) =>
          bindings.measureLoadedSourceLoudness(
            hash,
            serialHi: info.serialHi,
            serialLo: info.serialLo,
            generationHi: info.generationHi,
            generationLo: info.generationLo,
            startFrame: startFrame,
            frameCount: frameCount,
            binFrames: binFrames,
            filterState: state,
            powers: powers,
          ),
    );
  }

  LoadedSourceLoudnessValidity _forkLoadedSourceLoudnessValidity(
    AudioSource source,
    LoadedSourceLoudness measurement,
  ) {
    final soloud = _soloud;
    final hash = source.soundHash;
    return loadedSourceLoudnessValidity(
      measurement: measurement,
      isLive: loadedSourceIsLive(
        engineInitialized: soloud.isInitialized,
        sameEngineSession: true,
        registered: soloud._activeSounds[hash],
        source: source,
      ),
      readInfo: () => soloud._controller.soLoudFFI.getLoadedSourcePcmInfo(hash),
    );
  }

  /// Called by `SoLoud._predeinit` before it requests the engine shutdown.
  void _forkBeforeEngineShutdown() {
    _engineSession++;
  }

  /// Called at the end of `SoLoud._predeinit`: a capture session ends with
  /// the engine.
  void _forkAfterPredeinit() {
    if (_soloud._controller.soLoudFFI.isCaptureRecording()) {
      _soloud._controller.soLoudFFI.cancelCapture();
    }
    _clearCapturePaths();
  }
}
