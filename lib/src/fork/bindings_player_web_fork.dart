// fork: the web side of GPhil's additions to the bindings. Capture, the
// domain idle stop and playback anchors are not available on the web; atomic
// voice-group start and handoff, the voice envelope and the loaded-source
// loudness measurement call the WASM exports, seekPrecise calls seek, and
// setLoopGap does nothing.
// See FORK_MAINTENANCE.md.
part of '../bindings/bindings_player_web.dart';

/// The fork's overrides of [FlutterSoLoud] for the web.
mixin _FlutterSoLoudWebFork on FlutterSoLoud {
  @override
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
  }) => throw SoLoudCppException.fromPlayerError(PlayerErrors.notImplemented);

  @override
  ({CaptureControlResult result, List<SoLoudCapturePauseResult>? info})
  pauseCaptureMultiV4() =>
      throw SoLoudCppException.fromPlayerError(PlayerErrors.notImplemented);

  @override
  SoLoudCaptureMultiStopResult stopCaptureMultiV4(
    List<String> paths,
    List<String?> mirrorPaths,
  ) => throw SoLoudCppException.fromPlayerError(PlayerErrors.notImplemented);

  @override
  List<SoLoudCaptureLevelSnapshot> getCaptureLevelSnapshotsMultiV4() =>
      throw SoLoudCppException.fromPlayerError(PlayerErrors.notImplemented);

  @override
  List<SoLoudCaptureHealth> getCaptureHealthMultiV4() =>
      throw SoLoudCppException.fromPlayerError(PlayerErrors.notImplemented);

  @override
  bool requestAudioDeviceIdleStop() => false;

  @override
  List<CaptureDevice> listCaptureDevices() {
    return const [];
  }

  @override
  List<CaptureDevice> listCaptureDevicesV2() => listCaptureDevices();

  @override
  List<CaptureDevice> listCaptureDevicesV3() => listCaptureDevices();

  @override
  VoiceGroupStartResult scheduleVoiceGroupStartAt(
    SoundHandle voiceGroupHandle,
    SoundHandle requiredMain,
    int expectedMemberCount,
    Duration engineDeadline,
  ) {
    final result = wasmScheduleVoiceGroupStartAt(
      voiceGroupHandle.id,
      requiredMain.id,
      expectedMemberCount,
      engineDeadline.toDouble(),
    );
    return VoiceGroupStartResult.fromValue(result);
  }

  @override
  PlayerErrors handoffVoiceGroups(
    List<SoundHandle> outgoing,
    List<SoundHandle> incoming,
    Duration fade,
  ) {
    // One block for both lists: the outgoing ids, then the incoming ones.
    final ids = [...outgoing, ...incoming];
    final ptr = wasmMalloc(ids.length * 4);
    if (ptr == 0) {
      return PlayerErrors.outOfMemory;
    }
    try {
      for (var i = 0; i < ids.length; i++) {
        wasmSetValue(ptr + i * 4, ids[i].id, 'i32');
      }
      return PlayerErrors.values[wasmHandoffVoiceGroups(
        ptr,
        outgoing.length,
        ptr + outgoing.length * 4,
        incoming.length,
        fade.toDouble(),
      )];
    } finally {
      wasmFree(ptr);
    }
  }

  @override
  ({PlayerErrors error, PlaybackAnchors? result}) getPlaybackAnchors(
    List<SoundHandle> handles,
  ) {
    return (
      error: PlayerErrors.noError,
      result: PlaybackAnchors(
        engineTimeSeconds: wasmGetEngineTime(),
        anchors: [
          for (var i = 0; i < handles.length; i++)
            const PlaybackAnchor.unknown(PlaybackAnchorState.unsupported),
        ],
      ),
    );
  }

  @override
  PlayerErrors seekPrecise(SoundHandle handle, double seconds) {
    if (!seconds.isFinite) {
      return PlayerErrors.invalidParameter;
    }
    // `_seek` takes a float, so a larger time would arrive as infinity and
    // be rejected; the native export instead seeks to the end.
    final clamped = seconds.clamp(0.0, _largestFloat);
    return PlayerErrors.values[wasmSeek(handle.id, clamped)];
  }

  @override
  PlayerErrors seekFrame(SoundHandle handle, int frame) =>
      PlayerErrors.notImplemented;

  @override
  PlayerErrors setVoiceEnvelope(SoundHandle handle, VoiceEnvelope envelope) {
    JSAny frames(int value) => wasmBigInt(BigInt.from(value).toString());
    final error = wasmSetVoiceEnvelope(
      handle.id,
      envelope.clipGain,
      frames(envelope.fadeInStartFrame),
      frames(envelope.fadeInLengthFrames),
      envelope.fadeInCurve.value,
      frames(envelope.fadeOutStartFrame),
      frames(envelope.fadeOutLengthFrames),
      envelope.fadeOutCurve.value,
      frames(envelope.boundaryInLengthFrames),
      frames(envelope.boundaryOutStartFrame),
      frames(envelope.boundaryOutLengthFrames),
    );
    return PlayerErrors.values[error];
  }

  @override
  PlayerErrors clearVoiceEnvelope(SoundHandle handle) =>
      PlayerErrors.values[wasmClearVoiceEnvelope(handle.id)];

  @override
  PlayerErrors setLoopGap(SoundHandle handle, Duration gap) =>
      PlayerErrors.noError;

  static const double _largestFloat = 3.4028234663852886e38;

  @override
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
  getLoadedSourcePcmInfo(SoundHash soundHash) {
    final out = wasmMalloc(7 * 4);
    if (out == 0) {
      return (
        status: LoadedSourceLoudnessStatus.unsupported,
        serialHi: 0,
        serialLo: 0,
        generationHi: 0,
        generationLo: 0,
        sampleRate: 0,
        channels: 0,
        frameCount: 0,
      );
    }
    try {
      int word(int index) =>
          wasmGetI32Value(out + index * 4, 'i32').toUnsigned(32);
      final status = wasmGetLoadedSourcePcmInfo(
        soundHash.hash,
        out,
        out + 4,
        out + 8,
        out + 12,
        out + 16,
        out + 20,
        out + 24,
      );
      return (
        status: LoadedSourceLoudnessStatus.fromValue(status),
        serialHi: word(0),
        serialLo: word(1),
        generationHi: word(2),
        generationLo: word(3),
        sampleRate: word(4),
        channels: word(5),
        frameCount: word(6),
      );
    } finally {
      wasmFree(out);
    }
  }

  @override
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
  }) {
    // The native step reads and writes exactly this many doubles of state.
    if (filterState.length != loadedSourceLoudnessStateSize || powers.isEmpty) {
      return (
        status: LoadedSourceLoudnessStatus.invalidArgument,
        powersWritten: 0,
      );
    }
    // One block: the filter state, the powers, then the written count.
    final statePtr = wasmMalloc((filterState.length + powers.length) * 8 + 8);
    if (statePtr == 0) {
      return (status: LoadedSourceLoudnessStatus.unsupported, powersWritten: 0);
    }
    final powersPtr = statePtr + filterState.length * 8;
    final writtenPtr = powersPtr + powers.length * 8;
    try {
      for (var i = 0; i < filterState.length; i++) {
        wasmSetF64Value(statePtr + i * 8, filterState[i], 'double');
      }
      final status = LoadedSourceLoudnessStatus.fromValue(
        wasmMeasureLoadedSourceLoudness(
          soundHash.hash,
          serialHi,
          serialLo,
          generationHi,
          generationLo,
          startFrame,
          frameCount,
          binFrames,
          statePtr,
          powersPtr,
          powers.length,
          writtenPtr,
        ),
      );
      if (status != LoadedSourceLoudnessStatus.ok) {
        return (status: status, powersWritten: 0);
      }
      final count = wasmGetI32Value(writtenPtr, 'i32').toUnsigned(32);
      for (var i = 0; i < filterState.length; i++) {
        filterState[i] = wasmGetF64Value(statePtr + i * 8, 'double');
      }
      for (var i = 0; i < count; i++) {
        powers[i] = wasmGetF64Value(powersPtr + i * 8, 'double');
      }
      return (status: status, powersWritten: count);
    } finally {
      wasmFree(statePtr);
    }
  }

  @override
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
  ) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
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
  }) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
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
  }) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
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
  }) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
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
  }) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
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
  }) {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureStartResult? result})
  startCaptureListenV3({
    required int sampleRate,
    required int channels,
    required int bufferSizeFrames,
    required double inputGainDb,
    required CaptureDevice? device,
    required int inputChannelOffset,
    required String? expectedDeviceUid,
  }) => (error: PlayerErrors.notImplemented, result: null);

  @override
  ({PlayerErrors error, SoLoudCaptureStopResult? result}) stopCapture() {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  PlayerErrors cancelCapture() => PlayerErrors.notImplemented;

  @override
  bool isCaptureRecording() => false;

  @override
  ({PlayerErrors error, SoLoudCaptureClockSnapshot? result})
  getCaptureClockSnapshot() {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureLevelSnapshot? result})
  getCaptureLevelSnapshot() {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureHealth? result}) getCaptureHealth() {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureMonitorState? result})
  getCaptureMonitorState() {
    return (error: PlayerErrors.notImplemented, result: null);
  }

  @override
  int revokeCaptureMonitor() => 0;

  @override
  PlayerErrors setCaptureMonitor({
    required bool enabled,
    required double volume,
    required int expectedGeneration,
  }) => PlayerErrors.notImplemented;

  @override
  ({PlayerErrors error, double seconds}) getCaptureInputLatency() {
    return (error: PlayerErrors.notImplemented, seconds: 0);
  }

  @override
  ({CaptureControlResult result, SoLoudCapturePauseResult? info})
  pauseCapture() {
    return (result: CaptureControlResult.notImplemented, info: null);
  }

  @override
  ({CaptureControlResult result, SoLoudCaptureResumeResult? info})
  resumeCapture() {
    return (result: CaptureControlResult.notImplemented, info: null);
  }
}

/// The names a stream's callbacks are published under on `globalThis`
/// (setBufferStream, setPullBufferStream), followed by the stream's hash.
/// The C++ side (audiobuffer.cpp, pull_buffer_stream.cpp) calls one only
/// when it is a function, so a deleted name makes a late event a no-op.
const List<String> _streamCallbackPrefixes = [
  'dartOnBufferingCallback_',
  'dartOnMetadataCallback_',
  'dartOnMoreDataIsNeededCallback_',
  'dartOnAudioDurationCallback_',
];

/// Deletes the stream [hash]'s callbacks from `globalThis`. Without this the
/// page keeps every disposed stream's Dart closures, and what they capture,
/// for as long as it is open.
void _forgetStreamCallbacks(int hash) {
  for (final prefix in _streamCallbackPrefixes) {
    globalThis.delete('$prefix$hash'.toJS);
  }
}

/// Forgets every stream in [streamIds] (see [_forgetStreamCallbacks]) and
/// clears it.
void _forgetStreams(Map<int, int> streamIds) {
  streamIds.keys.forEach(_forgetStreamCallbacks);
  streamIds.clear();
}
