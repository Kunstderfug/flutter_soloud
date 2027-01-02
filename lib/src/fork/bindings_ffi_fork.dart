// fork: the native side of GPhil's additions to the bindings: microphone
// capture with its Dart-owned output storage, the domain idle stop, atomic
// voice-group start, playback anchors and the loaded-source loudness
// measurement. See FORK_MAINTENANCE.md.
part of '../bindings/bindings_player_ffi.dart';

// ignore_for_file: omit_local_variable_types

/// The fork's overrides of [FlutterSoLoud] for native platforms.
mixin _FlutterSoLoudFfiFork on FlutterSoLoud {
  ffi.Pointer<ffi.Float>? _captureLevelCurrentPeak;
  ffi.Pointer<ffi.Float>? _captureLevelCurrentRms;
  ffi.Pointer<ffi.Float>? _captureLevelPeakSinceLastRead;
  ffi.Pointer<ffi.Float>? _captureLevelHeldPeak;
  ffi.Pointer<ffi.Uint64>? _captureLevelFrameCount;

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
  }) => _startCaptureMultiV4(
    lanes,
    sampleRate,
    bufferSizeFrames,
    captureDeviceID,
    expectedDeviceUid,
    wavBitsPerSample,
    mirrorFormat,
    mirrorBitsPerSample,
    mirrorBitrate,
    listenOnly: listenOnly,
  );

  @override
  ({CaptureControlResult result, List<SoLoudCapturePauseResult>? info})
  pauseCaptureMultiV4() => _pauseCaptureMultiV4();

  @override
  SoLoudCaptureMultiStopResult stopCaptureMultiV4(
    List<String> paths,
    List<String?> mirrorPaths,
  ) => _stopCaptureMultiV4(paths, mirrorPaths);

  @override
  List<SoLoudCaptureLevelSnapshot> getCaptureLevelSnapshotsMultiV4() =>
      _getCaptureLevelSnapshotsMultiV4();

  @override
  List<SoLoudCaptureHealth> getCaptureHealthMultiV4() =>
      _getCaptureHealthMultiV4();

  @override
  List<CaptureDevice> listCaptureDevices() {
    final ret = <CaptureDevice>[];
    final ffi.Pointer<ffi.Pointer<ffi.Char>> deviceNames = calloc(
      ffi.sizeOf<ffi.Pointer<ffi.Pointer<ffi.Char>>>() * 255,
    );
    final ffi.Pointer<ffi.Pointer<ffi.Int>> deviceIds = calloc(
      ffi.sizeOf<ffi.Pointer<ffi.Pointer<ffi.Int>>>() * 50,
    );
    final ffi.Pointer<ffi.Pointer<ffi.Int>> deviceIsDefault = calloc(
      ffi.sizeOf<ffi.Pointer<ffi.Pointer<ffi.Int>>>() * 50,
    );
    final ffi.Pointer<ffi.Int> nDevices = calloc();

    native.listCaptureDevices(
      deviceNames,
      deviceIds,
      deviceIsDefault,
      nDevices,
    );

    final ndev = nDevices.value;
    for (var i = 0; i < ndev; i++) {
      final s1 = (deviceNames + i).value;
      final s = s1.cast<Utf8>().toDartString();
      final id1 = (deviceIds + i).value;
      final id = id1.value;
      final n1 = (deviceIsDefault + i).value;
      final n = n1.value;
      ret.add(CaptureDevice(id, n == 1, s));
    }

    native.freeListCaptureDevices(
      deviceNames,
      deviceIds,
      deviceIsDefault,
      ndev,
    );

    calloc
      ..free(deviceNames)
      ..free(deviceIds)
      ..free(deviceIsDefault)
      ..free(nDevices);
    return ret;
  }

  @override
  List<CaptureDevice> listCaptureDevicesV2() => _devices(withUid: false);

  @override
  List<CaptureDevice> listCaptureDevicesV3() => _devices(withUid: true);

  List<CaptureDevice> _devices({required bool withUid}) {
    var capacity = 32;
    while (true) {
      final (devices, available) = _listDevices(capacity, withUid: withUid);
      if (available <= capacity) return devices;
      capacity = available;
    }
  }

  (List<CaptureDevice>, int available) _listDevices(
    int capacity, {
    required bool withUid,
  }) {
    return using((arena) {
      final names = arena<ffi.Pointer<ffi.Char>>(capacity);
      final ids = arena<ffi.UnsignedInt>(capacity);
      final isDefault = arena<ffi.UnsignedInt>(capacity);
      final nativeChannels = arena<ffi.UnsignedInt>(capacity);
      final count = arena<ffi.UnsignedInt>();
      final available = arena<ffi.UnsignedInt>();
      final uids = withUid
          ? arena<ffi.Pointer<ffi.Char>>(capacity)
          : ffi.nullptr;
      final error = withUid
          ? native.listCaptureDevicesV3(
              names,
              ids,
              isDefault,
              nativeChannels,
              uids,
              capacity,
              count,
              available,
            )
          : native.listCaptureDevicesV2(
              names,
              ids,
              isDefault,
              nativeChannels,
              capacity,
              count,
              available,
            );
      if (error != native.PlayerErrors.noError) return (const [], 0);
      try {
        return (
          [
            for (var i = 0; i < count.value; i++)
              CaptureDevice(
                ids[i],
                isDefault[i] == 1,
                names[i].cast<Utf8>().toDartString(),
                nativeChannels: nativeChannels[i],
                deviceUid: withUid ? uids[i].cast<Utf8>().toDartString() : '',
              ),
          ],
          available.value,
        );
      } finally {
        if (withUid) {
          native.freeListCaptureDevicesV3(names, uids, count.value);
        } else {
          native.freeListCaptureDevicesV2(names, count.value);
        }
      }
    });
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
    final pathPtr = path.toNativeUtf8();
    final mirrorPathPtr = (mirrorPath ?? '').toNativeUtf8();
    final actualSampleRate = calloc<ffi.UnsignedInt>();
    final actualChannels = calloc<ffi.UnsignedInt>();
    final sessionStartHostTimeNanos = calloc<ffi.Uint64>();
    final captureStartHostTimeNanos = calloc<ffi.Uint64>();
    final actualMirrorFormat = calloc<ffi.UnsignedInt>();
    final mirrorActive = calloc<ffi.UnsignedInt>();
    final error = native.startCapture(
      pathPtr.cast(),
      sampleRate,
      channels,
      bufferSizeFrames,
      inputGainDb,
      device?.id ?? -1,
      mirrorPathPtr.cast(),
      mirrorFormat.index,
      mirrorBitsPerSample,
      actualSampleRate,
      actualChannels,
      sessionStartHostTimeNanos,
      captureStartHostTimeNanos,
      actualMirrorFormat,
      mirrorActive,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureStartResult(
            path: path,
            sampleRate: actualSampleRate.value,
            channels: actualChannels.value,
            bufferSizeFrames: bufferSizeFrames,
            sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
            captureStartHostTimeNanos: captureStartHostTimeNanos.value,
            mirrorPath: mirrorPath,
            mirrorFormat: soLoudCaptureMirrorFormatFromValue(
              actualMirrorFormat.value,
            ),
            mirrorBitsPerSample: mirrorBitsPerSample,
            mirrorActive: mirrorActive.value != 0,
          )
        : null;
    calloc
      ..free(pathPtr)
      ..free(mirrorPathPtr)
      ..free(actualSampleRate)
      ..free(actualChannels)
      ..free(sessionStartHostTimeNanos)
      ..free(captureStartHostTimeNanos)
      ..free(actualMirrorFormat)
      ..free(mirrorActive);
    return (error: PlayerErrors.values[error.value], result: result);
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
    final pathPtr = path.toNativeUtf8();
    final mirrorPathPtr = (mirrorPath ?? '').toNativeUtf8();
    final handle = calloc<ffi.UnsignedInt>();
    final actualSampleRate = calloc<ffi.UnsignedInt>();
    final actualChannels = calloc<ffi.UnsignedInt>();
    final sessionStartHostTimeNanos = calloc<ffi.Uint64>();
    final captureStartHostTimeNanos = calloc<ffi.Uint64>();
    final playbackStartHostTimeNanos = calloc<ffi.Uint64>();
    final actualMirrorFormat = calloc<ffi.UnsignedInt>();
    final mirrorActive = calloc<ffi.UnsignedInt>();
    final error = native.startCaptureAndPlay(
      pathPtr.cast(),
      soundHash.hash,
      busId,
      sampleRate,
      channels,
      bufferSizeFrames,
      volume,
      pan,
      startAt.toDouble(),
      looping,
      loopingStartAt.toDouble(),
      inputGainDb,
      device?.id ?? -1,
      mirrorPathPtr.cast(),
      mirrorFormat.index,
      mirrorBitsPerSample,
      handle,
      actualSampleRate,
      actualChannels,
      sessionStartHostTimeNanos,
      captureStartHostTimeNanos,
      playbackStartHostTimeNanos,
      actualMirrorFormat,
      mirrorActive,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCapturePlaybackStartResult(
            path: path,
            handle: handle.value,
            sampleRate: actualSampleRate.value,
            channels: actualChannels.value,
            bufferSizeFrames: bufferSizeFrames,
            sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
            captureStartHostTimeNanos: captureStartHostTimeNanos.value,
            playbackStartHostTimeNanos: playbackStartHostTimeNanos.value,
            mirrorPath: mirrorPath,
            mirrorFormat: soLoudCaptureMirrorFormatFromValue(
              actualMirrorFormat.value,
            ),
            mirrorBitsPerSample: mirrorBitsPerSample,
            mirrorActive: mirrorActive.value != 0,
          )
        : null;
    calloc
      ..free(pathPtr)
      ..free(mirrorPathPtr)
      ..free(handle)
      ..free(actualSampleRate)
      ..free(actualChannels)
      ..free(sessionStartHostTimeNanos)
      ..free(captureStartHostTimeNanos)
      ..free(playbackStartHostTimeNanos)
      ..free(actualMirrorFormat)
      ..free(mirrorActive);
    return (error: PlayerErrors.values[error.value], result: result);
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
    return using((arena) {
      final actualSampleRate = arena<ffi.UnsignedInt>();
      final actualChannels = arena<ffi.UnsignedInt>();
      final sessionStart = arena<ffi.Uint64>();
      final captureStart = arena<ffi.Uint64>();
      final actualMirrorFormat = arena<ffi.UnsignedInt>();
      final mirrorActive = arena<ffi.UnsignedInt>();
      final error = native.startCaptureV2(
        path.toNativeUtf8(allocator: arena).cast(),
        sampleRate,
        channels,
        bufferSizeFrames,
        inputGainDb,
        device?.id ?? -1,
        wavBitsPerSample,
        (mirrorPath ?? '').toNativeUtf8(allocator: arena).cast(),
        mirrorFormat.index,
        mirrorBitsPerSample,
        mirrorBitrate,
        actualSampleRate,
        actualChannels,
        sessionStart,
        captureStart,
        actualMirrorFormat,
        mirrorActive,
      );
      final result = error == native.PlayerErrors.noError
          ? SoLoudCaptureStartResult(
              path: path,
              sampleRate: actualSampleRate.value,
              channels: actualChannels.value,
              bufferSizeFrames: bufferSizeFrames,
              sessionStartHostTimeNanos: sessionStart.value,
              captureStartHostTimeNanos: captureStart.value,
              mirrorPath: mirrorPath,
              mirrorFormat: soLoudCaptureMirrorFormatFromValue(
                actualMirrorFormat.value,
              ),
              mirrorBitsPerSample: mirrorBitsPerSample,
              mirrorActive: mirrorActive.value != 0,
            )
          : null;
      return (error: PlayerErrors.values[error.value], result: result);
    });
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
    return using((arena) {
      final handle = arena<ffi.UnsignedInt>();
      final actualSampleRate = arena<ffi.UnsignedInt>();
      final actualChannels = arena<ffi.UnsignedInt>();
      final sessionStart = arena<ffi.Uint64>();
      final captureStart = arena<ffi.Uint64>();
      final playbackStart = arena<ffi.Uint64>();
      final actualMirrorFormat = arena<ffi.UnsignedInt>();
      final mirrorActive = arena<ffi.UnsignedInt>();
      final error = native.startCaptureAndPlayV2(
        path.toNativeUtf8(allocator: arena).cast(),
        soundHash.hash,
        busId,
        sampleRate,
        channels,
        bufferSizeFrames,
        volume,
        pan,
        startAt.toDouble(),
        looping,
        loopingStartAt.toDouble(),
        inputGainDb,
        device?.id ?? -1,
        wavBitsPerSample,
        (mirrorPath ?? '').toNativeUtf8(allocator: arena).cast(),
        mirrorFormat.index,
        mirrorBitsPerSample,
        mirrorBitrate,
        handle,
        actualSampleRate,
        actualChannels,
        sessionStart,
        captureStart,
        playbackStart,
        actualMirrorFormat,
        mirrorActive,
      );
      final result = error == native.PlayerErrors.noError
          ? SoLoudCapturePlaybackStartResult(
              path: path,
              handle: handle.value,
              sampleRate: actualSampleRate.value,
              channels: actualChannels.value,
              bufferSizeFrames: bufferSizeFrames,
              sessionStartHostTimeNanos: sessionStart.value,
              captureStartHostTimeNanos: captureStart.value,
              playbackStartHostTimeNanos: playbackStart.value,
              mirrorPath: mirrorPath,
              mirrorFormat: soLoudCaptureMirrorFormatFromValue(
                actualMirrorFormat.value,
              ),
              mirrorBitsPerSample: mirrorBitsPerSample,
              mirrorActive: mirrorActive.value != 0,
            )
          : null;
      return (error: PlayerErrors.values[error.value], result: result);
    });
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
    return using((arena) {
      final actualSampleRate = arena<ffi.UnsignedInt>();
      final actualChannels = arena<ffi.UnsignedInt>();
      final sessionStart = arena<ffi.Uint64>();
      final captureStart = arena<ffi.Uint64>();
      final actualMirrorFormat = arena<ffi.UnsignedInt>();
      final mirrorActive = arena<ffi.UnsignedInt>();
      final error = native.startCaptureV3(
        path.toNativeUtf8(allocator: arena).cast(),
        sampleRate,
        channels,
        bufferSizeFrames,
        inputGainDb,
        device?.id ?? -1,
        inputChannelOffset,
        (expectedDeviceUid ?? device?.deviceUid ?? '')
            .toNativeUtf8(allocator: arena)
            .cast(),
        wavBitsPerSample,
        (mirrorPath ?? '').toNativeUtf8(allocator: arena).cast(),
        mirrorFormat.index,
        mirrorBitsPerSample,
        mirrorBitrate,
        actualSampleRate,
        actualChannels,
        sessionStart,
        captureStart,
        actualMirrorFormat,
        mirrorActive,
      );
      final result = error == native.PlayerErrors.noError
          ? SoLoudCaptureStartResult(
              path: path,
              sampleRate: actualSampleRate.value,
              channels: actualChannels.value,
              bufferSizeFrames: bufferSizeFrames,
              sessionStartHostTimeNanos: sessionStart.value,
              captureStartHostTimeNanos: captureStart.value,
              mirrorPath: mirrorPath,
              mirrorFormat: soLoudCaptureMirrorFormatFromValue(
                actualMirrorFormat.value,
              ),
              mirrorBitsPerSample: mirrorBitsPerSample,
              mirrorActive: mirrorActive.value != 0,
            )
          : null;
      return (error: PlayerErrors.values[error.value], result: result);
    });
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
    return using((arena) {
      final handle = arena<ffi.UnsignedInt>();
      final actualSampleRate = arena<ffi.UnsignedInt>();
      final actualChannels = arena<ffi.UnsignedInt>();
      final sessionStart = arena<ffi.Uint64>();
      final captureStart = arena<ffi.Uint64>();
      final playbackStart = arena<ffi.Uint64>();
      final actualMirrorFormat = arena<ffi.UnsignedInt>();
      final mirrorActive = arena<ffi.UnsignedInt>();
      final error = native.startCaptureAndPlayV3(
        path.toNativeUtf8(allocator: arena).cast(),
        soundHash.hash,
        busId,
        sampleRate,
        channels,
        bufferSizeFrames,
        volume,
        pan,
        startAt.toDouble(),
        looping,
        loopingStartAt.toDouble(),
        inputGainDb,
        device?.id ?? -1,
        inputChannelOffset,
        (expectedDeviceUid ?? device?.deviceUid ?? '')
            .toNativeUtf8(allocator: arena)
            .cast(),
        wavBitsPerSample,
        (mirrorPath ?? '').toNativeUtf8(allocator: arena).cast(),
        mirrorFormat.index,
        mirrorBitsPerSample,
        mirrorBitrate,
        handle,
        actualSampleRate,
        actualChannels,
        sessionStart,
        captureStart,
        playbackStart,
        actualMirrorFormat,
        mirrorActive,
      );
      final result = error == native.PlayerErrors.noError
          ? SoLoudCapturePlaybackStartResult(
              path: path,
              handle: handle.value,
              sampleRate: actualSampleRate.value,
              channels: actualChannels.value,
              bufferSizeFrames: bufferSizeFrames,
              sessionStartHostTimeNanos: sessionStart.value,
              captureStartHostTimeNanos: captureStart.value,
              playbackStartHostTimeNanos: playbackStart.value,
              mirrorPath: mirrorPath,
              mirrorFormat: soLoudCaptureMirrorFormatFromValue(
                actualMirrorFormat.value,
              ),
              mirrorBitsPerSample: mirrorBitsPerSample,
              mirrorActive: mirrorActive.value != 0,
            )
          : null;
      return (error: PlayerErrors.values[error.value], result: result);
    });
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
  }) {
    return using((arena) {
      final actualSampleRate = arena<ffi.UnsignedInt>();
      final actualChannels = arena<ffi.UnsignedInt>();
      final sessionStart = arena<ffi.Uint64>();
      final captureStart = arena<ffi.Uint64>();
      final error = native.startCaptureListenV3(
        sampleRate,
        channels,
        bufferSizeFrames,
        inputGainDb,
        device?.id ?? -1,
        inputChannelOffset,
        (expectedDeviceUid ?? device?.deviceUid ?? '')
            .toNativeUtf8(allocator: arena)
            .cast(),
        actualSampleRate,
        actualChannels,
        sessionStart,
        captureStart,
      );
      final result = error == native.PlayerErrors.noError
          ? SoLoudCaptureStartResult(
              path: '',
              sampleRate: actualSampleRate.value,
              channels: actualChannels.value,
              bufferSizeFrames: bufferSizeFrames,
              sessionStartHostTimeNanos: sessionStart.value,
              captureStartHostTimeNanos: captureStart.value,
            )
          : null;
      return (error: PlayerErrors.values[error.value], result: result);
    });
  }

  @override
  ({PlayerErrors error, SoLoudCaptureStopResult? result}) stopCapture() {
    final sampleRate = calloc<ffi.UnsignedInt>();
    final channels = calloc<ffi.UnsignedInt>();
    final frameCount = calloc<ffi.Uint64>();
    final sessionStartHostTimeNanos = calloc<ffi.Uint64>();
    final captureStartHostTimeNanos = calloc<ffi.Uint64>();
    final firstInputBufferHostTimeNanos = calloc<ffi.Uint64>();
    final firstInputBufferFrameIndex = calloc<ffi.Uint64>();
    final captureStopHostTimeNanos = calloc<ffi.Uint64>();
    final mirrorFormat = calloc<ffi.UnsignedInt>();
    final mirrorSucceeded = calloc<ffi.UnsignedInt>();
    final mirrorFrameCount = calloc<ffi.Uint64>();
    final writerOverflowFrames = calloc<ffi.Uint64>();
    final writerSilenceFrames = calloc<ffi.Uint64>();
    final writerFailed = calloc<ffi.UnsignedInt>();
    final error = native.stopCapture(
      sampleRate,
      channels,
      frameCount,
      sessionStartHostTimeNanos,
      captureStartHostTimeNanos,
      firstInputBufferHostTimeNanos,
      firstInputBufferFrameIndex,
      captureStopHostTimeNanos,
      mirrorFormat,
      mirrorSucceeded,
      mirrorFrameCount,
      writerOverflowFrames,
      writerSilenceFrames,
      writerFailed,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureStopResult(
            path: '',
            sampleRate: sampleRate.value,
            channels: channels.value,
            frameCount: frameCount.value,
            duration: Duration(
              microseconds: sampleRate.value <= 0
                  ? 0
                  : (frameCount.value *
                            Duration.microsecondsPerSecond /
                            sampleRate.value)
                        .round(),
            ),
            sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
            captureStartHostTimeNanos: captureStartHostTimeNanos.value,
            firstInputBufferHostTimeNanos:
                firstInputBufferHostTimeNanos.value == 0
                ? null
                : firstInputBufferHostTimeNanos.value,
            firstInputBufferFrameIndex: firstInputBufferHostTimeNanos.value == 0
                ? null
                : firstInputBufferFrameIndex.value,
            captureStopHostTimeNanos: captureStopHostTimeNanos.value,
            mirrorFormat: soLoudCaptureMirrorFormatFromValue(
              mirrorFormat.value,
            ),
            mirrorSucceeded: mirrorSucceeded.value != 0,
            mirrorFrameCount: mirrorFrameCount.value,
            writerOverflowFrames: writerOverflowFrames.value,
            writerSilenceFrames: writerSilenceFrames.value,
            writerFailed: writerFailed.value != 0,
          )
        : null;
    calloc
      ..free(sampleRate)
      ..free(channels)
      ..free(frameCount)
      ..free(sessionStartHostTimeNanos)
      ..free(captureStartHostTimeNanos)
      ..free(firstInputBufferHostTimeNanos)
      ..free(firstInputBufferFrameIndex)
      ..free(captureStopHostTimeNanos)
      ..free(mirrorFormat)
      ..free(mirrorSucceeded)
      ..free(mirrorFrameCount)
      ..free(writerOverflowFrames)
      ..free(writerSilenceFrames)
      ..free(writerFailed);
    return (error: PlayerErrors.values[error.value], result: result);
  }

  @override
  PlayerErrors cancelCapture() {
    final error = native.cancelCapture();
    return PlayerErrors.values[error.value];
  }

  @override
  bool isCaptureRecording() => native.isCaptureRecording() == 1;

  @override
  ({PlayerErrors error, SoLoudCaptureClockSnapshot? result})
  getCaptureClockSnapshot() {
    final hostTimeNanos = calloc<ffi.Uint64>();
    final sessionStartHostTimeNanos = calloc<ffi.Uint64>();
    final sampleRate = calloc<ffi.UnsignedInt>();
    final inputDeviceFrame = calloc<ffi.Uint64>();
    final paused = calloc<ffi.UnsignedInt>();
    final pausedNanos = calloc<ffi.Uint64>();
    final pauseCount = calloc<ffi.UnsignedInt>();
    final lastPauseHostTimeNanos = calloc<ffi.Uint64>();
    final lastResumeHostTimeNanos = calloc<ffi.Uint64>();
    final lastResumeFirstInputHostTimeNanos = calloc<ffi.Uint64>();
    final lastInputBufferEndFrame = calloc<ffi.Uint64>();
    final lastInputBufferHostTimeNanos = calloc<ffi.Uint64>();
    final error = native.getCaptureClockSnapshotWithPause(
      hostTimeNanos,
      sessionStartHostTimeNanos,
      sampleRate,
      inputDeviceFrame,
      paused,
      pausedNanos,
      pauseCount,
      lastPauseHostTimeNanos,
      lastResumeHostTimeNanos,
      lastResumeFirstInputHostTimeNanos,
      lastInputBufferEndFrame,
      lastInputBufferHostTimeNanos,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureClockSnapshot(
            hostTimeNanos: hostTimeNanos.value,
            sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
            sampleRate: sampleRate.value,
            inputDeviceFrame: inputDeviceFrame.value,
            paused: paused.value != 0,
            pausedNanos: pausedNanos.value,
            pauseCount: pauseCount.value,
            lastPauseHostTimeNanos: lastPauseHostTimeNanos.value,
            lastResumeHostTimeNanos: lastResumeHostTimeNanos.value,
            lastResumeFirstInputHostTimeNanos:
                lastResumeFirstInputHostTimeNanos.value,
            lastInputBufferEndFrame: lastInputBufferEndFrame.value,
            lastInputBufferHostTimeNanos: lastInputBufferHostTimeNanos.value,
          )
        : null;
    calloc
      ..free(hostTimeNanos)
      ..free(sessionStartHostTimeNanos)
      ..free(sampleRate)
      ..free(inputDeviceFrame)
      ..free(paused)
      ..free(pausedNanos)
      ..free(pauseCount)
      ..free(lastPauseHostTimeNanos)
      ..free(lastResumeHostTimeNanos)
      ..free(lastResumeFirstInputHostTimeNanos)
      ..free(lastInputBufferEndFrame)
      ..free(lastInputBufferHostTimeNanos);
    return (error: PlayerErrors.values[error.value], result: result);
  }

  @override
  ({CaptureControlResult result, SoLoudCapturePauseResult? info})
  pauseCapture() {
    final pauseHostTimeNanos = calloc<ffi.Uint64>();
    final takeFrameCount = calloc<ffi.Uint64>();
    final fileFrameCount = calloc<ffi.Uint64>();
    final mirrorFrameCount = calloc<ffi.Uint64>();
    final writerOverflowFrames = calloc<ffi.Uint64>();
    final writerSilenceFrames = calloc<ffi.Uint64>();
    final writerFailed = calloc<ffi.UnsignedInt>();
    final flushed = calloc<ffi.UnsignedInt>();
    final inputDeviceStopped = calloc<ffi.UnsignedInt>();
    final result = CaptureControlResult.fromValue(
      native
          .pauseCapture(
            pauseHostTimeNanos,
            takeFrameCount,
            fileFrameCount,
            mirrorFrameCount,
            writerOverflowFrames,
            writerSilenceFrames,
            writerFailed,
            flushed,
            inputDeviceStopped,
          )
          .value,
    );
    final info = result == CaptureControlResult.ok
        ? SoLoudCapturePauseResult(
            pauseHostTimeNanos: pauseHostTimeNanos.value,
            takeFrameCount: takeFrameCount.value,
            fileFrameCount: fileFrameCount.value,
            mirrorFrameCount: mirrorFrameCount.value,
            writerOverflowFrames: writerOverflowFrames.value,
            writerSilenceFrames: writerSilenceFrames.value,
            writerFailed: writerFailed.value != 0,
            flushed: flushed.value != 0,
            inputDeviceStopped: inputDeviceStopped.value != 0,
          )
        : null;
    calloc
      ..free(pauseHostTimeNanos)
      ..free(takeFrameCount)
      ..free(fileFrameCount)
      ..free(mirrorFrameCount)
      ..free(writerOverflowFrames)
      ..free(writerSilenceFrames)
      ..free(writerFailed)
      ..free(flushed)
      ..free(inputDeviceStopped);
    return (result: result, info: info);
  }

  @override
  ({CaptureControlResult result, SoLoudCaptureResumeResult? info})
  resumeCapture() {
    final resumeHostTimeNanos = calloc<ffi.Uint64>();
    final resumeFrameIndex = calloc<ffi.Uint64>();
    final pausedNanos = calloc<ffi.Uint64>();
    final inputDeviceStarted = calloc<ffi.UnsignedInt>();
    final result = CaptureControlResult.fromValue(
      native
          .resumeCapture(
            resumeHostTimeNanos,
            resumeFrameIndex,
            pausedNanos,
            inputDeviceStarted,
          )
          .value,
    );
    final info = result == CaptureControlResult.ok
        ? SoLoudCaptureResumeResult(
            resumeHostTimeNanos: resumeHostTimeNanos.value,
            resumeFrameIndex: resumeFrameIndex.value,
            pausedNanos: pausedNanos.value,
            inputDeviceStarted: inputDeviceStarted.value != 0,
          )
        : null;
    calloc
      ..free(resumeHostTimeNanos)
      ..free(resumeFrameIndex)
      ..free(pausedNanos)
      ..free(inputDeviceStarted);
    return (result: result, info: info);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureLevelSnapshot? result})
  getCaptureLevelSnapshot() {
    _ensureCaptureLevelPointers();
    final currentPeak = _captureLevelCurrentPeak!;
    final currentRms = _captureLevelCurrentRms!;
    final peakSinceLastRead = _captureLevelPeakSinceLastRead!;
    final heldPeak = _captureLevelHeldPeak!;
    final frameCount = _captureLevelFrameCount!;
    final error = native.getCaptureLevelSnapshot(
      currentPeak,
      currentRms,
      peakSinceLastRead,
      heldPeak,
      frameCount,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureLevelSnapshot(
            currentPeak: currentPeak.value,
            currentRms: currentRms.value,
            peakSinceLastRead: peakSinceLastRead.value,
            heldPeak: heldPeak.value,
            frameCount: frameCount.value,
          )
        : null;
    return (error: PlayerErrors.values[error.value], result: result);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureHealth? result}) getCaptureHealth() {
    final frames = calloc<ffi.Uint64>(3);
    final flags = calloc<ffi.UnsignedInt>(3);
    final error = native.getCaptureHealth(
      frames,
      frames + 1,
      frames + 2,
      flags,
      flags + 1,
      flags + 2,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureHealth(
            writtenFrames: frames[0],
            overflowFrames: frames[1],
            silenceFrames: frames[2],
            writerFailed: flags[0] != 0,
            mirrorActive: flags[1] != 0,
            mirrorFailed: flags[2] != 0,
          )
        : null;
    calloc
      ..free(frames)
      ..free(flags);
    return (error: PlayerErrors.values[error.value], result: result);
  }

  @override
  ({PlayerErrors error, SoLoudCaptureMonitorState? result})
  getCaptureMonitorState() {
    final generation = calloc<ffi.Uint64>();
    final enabled = calloc<ffi.UnsignedInt>();
    final volume = calloc<ffi.Float>();
    final outputDeviceId = calloc<ffi.Uint32>();
    final error = native.getCaptureMonitorState(
      generation,
      enabled,
      volume,
      outputDeviceId,
    );
    final result = error == native.PlayerErrors.noError
        ? SoLoudCaptureMonitorState(
            routeGeneration: generation.value,
            enabled: enabled.value != 0,
            volume: volume.value,
            outputDeviceId: outputDeviceId.value,
          )
        : null;
    calloc
      ..free(generation)
      ..free(enabled)
      ..free(volume)
      ..free(outputDeviceId);
    return (error: PlayerErrors.values[error.value], result: result);
  }

  @override
  int revokeCaptureMonitor() => native.revokeCaptureMonitor();

  @override
  PlayerErrors setCaptureMonitor({
    required bool enabled,
    required double volume,
    required int expectedGeneration,
  }) {
    final error = native.setCaptureMonitor(
      enabled ? 1 : 0,
      volume,
      expectedGeneration,
    );
    return PlayerErrors.values[error.value];
  }

  @override
  ({PlayerErrors error, double seconds}) getCaptureInputLatency() {
    final seconds = calloc<ffi.Double>();
    final error = native.getCaptureInputLatency(seconds);
    final value = error == native.PlayerErrors.noError ? seconds.value : 0.0;
    calloc.free(seconds);
    return (error: PlayerErrors.values[error.value], seconds: value);
  }

  void _ensureCaptureLevelPointers() {
    _captureLevelCurrentPeak ??= calloc<ffi.Float>();
    _captureLevelCurrentRms ??= calloc<ffi.Float>();
    _captureLevelPeakSinceLastRead ??= calloc<ffi.Float>();
    _captureLevelHeldPeak ??= calloc<ffi.Float>();
    _captureLevelFrameCount ??= calloc<ffi.Uint64>();
  }

  void _disposeCaptureLevelPointers() {
    final currentPeak = _captureLevelCurrentPeak;
    final currentRms = _captureLevelCurrentRms;
    final peakSinceLastRead = _captureLevelPeakSinceLastRead;
    final heldPeak = _captureLevelHeldPeak;
    final frameCount = _captureLevelFrameCount;

    if (currentPeak != null) {
      calloc.free(currentPeak);
      _captureLevelCurrentPeak = null;
    }
    if (currentRms != null) {
      calloc.free(currentRms);
      _captureLevelCurrentRms = null;
    }
    if (peakSinceLastRead != null) {
      calloc.free(peakSinceLastRead);
      _captureLevelPeakSinceLastRead = null;
    }
    if (heldPeak != null) {
      calloc.free(heldPeak);
      _captureLevelHeldPeak = null;
    }
    if (frameCount != null) {
      calloc.free(frameCount);
      _captureLevelFrameCount = null;
    }
  }

  @override
  bool requestAudioDeviceIdleStop() => native.requestAudioDeviceIdleStop();

  @override
  VoiceGroupStartResult scheduleVoiceGroupStartAt(
    SoundHandle voiceGroupHandle,
    SoundHandle requiredMain,
    int expectedMemberCount,
    Duration engineDeadline,
  ) {
    final result = native.scheduleVoiceGroupStartAt(
      voiceGroupHandle.id,
      requiredMain.id,
      expectedMemberCount,
      engineDeadline.toDouble(),
    );
    return VoiceGroupStartResult.fromValue(result.value);
  }

  @override
  PlayerErrors handoffVoiceGroups(
    List<SoundHandle> outgoing,
    List<SoundHandle> incoming,
    Duration fade,
  ) {
    return using((arena) {
      ffi.Pointer<ffi.UnsignedInt> idsOf(List<SoundHandle> handles) {
        final ids = arena<ffi.UnsignedInt>(handles.length);
        for (var i = 0; i < handles.length; i++) {
          ids[i] = handles[i].id;
        }
        return ids;
      }

      final error = native.handoffVoiceGroups(
        idsOf(outgoing),
        outgoing.length,
        idsOf(incoming),
        incoming.length,
        fade.toDouble(),
      );
      return PlayerErrors.values[error.value];
    });
  }

  @override
  ({PlayerErrors error, PlaybackAnchors? result}) getPlaybackAnchors(
    List<SoundHandle> handles,
  ) {
    final count = handles.length;
    if (count == 0) {
      return (error: PlayerErrors.invalidParameter, result: null);
    }
    const valueCount = PlaybackAnchor.valueCount;
    final ids = calloc<ffi.UnsignedInt>(count);
    final engineTime = calloc<ffi.Double>();
    final values = calloc<ffi.Double>(count * valueCount);
    final states = calloc<ffi.Int>(count);
    try {
      for (var i = 0; i < count; i++) {
        ids[i] = handles[i].id;
      }
      final error = native.getPlaybackAnchors(
        ids,
        count,
        engineTime,
        values,
        states,
      );
      if (error != native.PlayerErrors.noError) {
        return (error: PlayerErrors.values[error.value], result: null);
      }
      final valueList = values.asTypedList(count * valueCount);
      return (
        error: PlayerErrors.noError,
        result: PlaybackAnchors(
          engineTimeSeconds: engineTime.value,
          anchors: [
            for (var i = 0; i < count; i++)
              PlaybackAnchor.fromNative(states[i], valueList, i * valueCount),
          ],
        ),
      );
    } finally {
      calloc
        ..free(ids)
        ..free(engineTime)
        ..free(values)
        ..free(states);
    }
  }

  @override
  PlayerErrors seekPrecise(SoundHandle handle, double seconds) {
    final error = native.seekPrecise(handle.id, seconds);
    return PlayerErrors.values[error.value];
  }

  @override
  PlayerErrors seekFrame(SoundHandle handle, int frame) {
    final error = native.seekFrame(handle.id, frame);
    return PlayerErrors.values[error.value];
  }

  @override
  PlayerErrors setVoiceEnvelope(SoundHandle handle, VoiceEnvelope envelope) {
    final error = native.setVoiceEnvelope(
      handle.id,
      envelope.clipGain,
      envelope.fadeInStartFrame,
      envelope.fadeInLengthFrames,
      envelope.fadeInCurve.value,
      envelope.fadeOutStartFrame,
      envelope.fadeOutLengthFrames,
      envelope.fadeOutCurve.value,
      envelope.boundaryInLengthFrames,
      envelope.boundaryOutStartFrame,
      envelope.boundaryOutLengthFrames,
    );
    return PlayerErrors.values[error.value];
  }

  @override
  PlayerErrors clearVoiceEnvelope(SoundHandle handle) {
    final error = native.clearVoiceEnvelope(handle.id);
    return PlayerErrors.values[error.value];
  }

  @override
  PlayerErrors setLoopGap(SoundHandle handle, Duration gap) {
    final error = native.setLoopGap(handle.id, gap.inMicroseconds / 1e6);
    return PlayerErrors.values[error.value];
  }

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
    return using((arena) {
      final out = arena<ffi.UnsignedInt>(7);
      final status = native.getLoadedSourcePcmInfo(
        soundHash.hash,
        out,
        out + 1,
        out + 2,
        out + 3,
        out + 4,
        out + 5,
        out + 6,
      );
      return (
        status: LoadedSourceLoudnessStatus.fromValue(status.value),
        serialHi: out[0],
        serialLo: out[1],
        generationHi: out[2],
        generationLo: out[3],
        sampleRate: out[4],
        channels: out[5],
        frameCount: out[6],
      );
    });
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
    return using((arena) {
      final state = arena<ffi.Double>(filterState.length);
      state.asTypedList(filterState.length).setAll(0, filterState);
      final out = arena<ffi.Double>(powers.length);
      final written = arena<ffi.UnsignedInt>();
      final status = LoadedSourceLoudnessStatus.fromValue(
        native
            .measureLoadedSourceLoudness(
              soundHash.hash,
              serialHi,
              serialLo,
              generationHi,
              generationLo,
              startFrame,
              frameCount,
              binFrames,
              state,
              out,
              powers.length,
              written,
            )
            .value,
      );
      if (status != LoadedSourceLoudnessStatus.ok) {
        return (status: status, powersWritten: 0);
      }
      final count = written.value;
      filterState.setAll(0, state.asTypedList(filterState.length));
      powers.setRange(0, count, out.asTypedList(count));
      return (status: status, powersWritten: count);
    });
  }
}
