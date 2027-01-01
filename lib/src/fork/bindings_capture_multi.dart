part of '../bindings/bindings_player_ffi.dart';

void _checkCaptureError(native.PlayerErrors error) {
  if (error != native.PlayerErrors.noError) {
    throw SoLoudCppException.fromPlayerError(PlayerErrors.values[error.value]);
  }
}

List<SoLoudCaptureStartResult> _startCaptureMultiV4(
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
}) => using((arena) {
  final laneCount = lanes.length;
  final uid = expectedDeviceUid.toNativeUtf8(allocator: arena).cast<ffi.Char>();
  final paths = arena<ffi.Pointer<ffi.Char>>(laneCount);
  final mirrorPaths = arena<ffi.Pointer<ffi.Char>>(laneCount);
  final channels = arena<ffi.UnsignedInt>(laneCount);
  final inputChannelOffsets = arena<ffi.Int>(laneCount);
  final inputGainDbs = arena<ffi.Float>(laneCount);
  for (var i = 0; i < laneCount; ++i) {
    final lane = lanes[i];
    channels[i] = lane.channels;
    inputChannelOffsets[i] = lane.inputChannelOffset;
    inputGainDbs[i] = lane.inputGainDb;
    if (!listenOnly) {
      paths[i] = lane.path.toNativeUtf8(allocator: arena).cast();
      mirrorPaths[i] = (lane.mirrorPath ?? '')
          .toNativeUtf8(allocator: arena)
          .cast();
    }
  }
  final actualSampleRate = arena<ffi.UnsignedInt>();
  final sessionStartHostTimeNanos = arena<ffi.Uint64>();
  final captureStartHostTimeNanos = arena<ffi.Uint64>();
  final actualChannels = arena<ffi.UnsignedInt>(laneCount);
  final actualMirrorFormats = arena<ffi.UnsignedInt>(laneCount);
  final mirrorActives = arena<ffi.UnsignedInt>(laneCount);
  _checkCaptureError(
    listenOnly
        ? native.startCaptureListenMultiV4(
            sampleRate,
            bufferSizeFrames,
            captureDeviceID,
            uid,
            laneCount,
            channels,
            inputChannelOffsets,
            inputGainDbs,
            actualSampleRate,
            sessionStartHostTimeNanos,
            captureStartHostTimeNanos,
            actualChannels,
          )
        : native.startCaptureMultiV4(
            sampleRate,
            bufferSizeFrames,
            captureDeviceID,
            uid,
            wavBitsPerSample,
            mirrorFormat.index,
            mirrorBitsPerSample,
            mirrorBitrate,
            laneCount,
            paths,
            mirrorPaths,
            channels,
            inputChannelOffsets,
            inputGainDbs,
            actualSampleRate,
            sessionStartHostTimeNanos,
            captureStartHostTimeNanos,
            actualChannels,
            actualMirrorFormats,
            mirrorActives,
          ),
  );
  return List.generate(
    laneCount,
    (i) => SoLoudCaptureStartResult(
      path: listenOnly ? '' : lanes[i].path,
      sampleRate: actualSampleRate.value,
      channels: actualChannels[i],
      bufferSizeFrames: bufferSizeFrames,
      sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
      captureStartHostTimeNanos: captureStartHostTimeNanos.value,
      mirrorActive: !listenOnly && mirrorActives[i] != 0,
      mirrorFormat: listenOnly
          ? SoLoudCaptureMirrorFormat.none
          : soLoudCaptureMirrorFormatFromValue(actualMirrorFormats[i]),
      mirrorBitsPerSample: mirrorBitsPerSample,
      mirrorPath: listenOnly ? null : lanes[i].mirrorPath,
    ),
    growable: false,
  );
});

({CaptureControlResult result, List<SoLoudCapturePauseResult>? info})
_pauseCaptureMultiV4() => using((arena) {
  final pauseHostTimeNanos = arena<ffi.Uint64>();
  final takeFrameCount = arena<ffi.Uint64>();
  final inputDeviceStopped = arena<ffi.UnsignedInt>();
  final laneCount = arena<ffi.UnsignedInt>();
  final fileFrameCounts = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final mirrorFrameCounts = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerOverflowFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerSilenceFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerFailed = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final flushed = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final result = CaptureControlResult.fromValue(
    native
        .pauseCaptureMultiV4(
          studioMaxCaptureLanes,
          pauseHostTimeNanos,
          takeFrameCount,
          inputDeviceStopped,
          laneCount,
          fileFrameCounts,
          mirrorFrameCounts,
          writerOverflowFrames,
          writerSilenceFrames,
          writerFailed,
          flushed,
        )
        .value,
  );
  return (
    result: result,
    info: result != CaptureControlResult.ok
        ? null
        : List.generate(
            laneCount.value,
            (i) => SoLoudCapturePauseResult(
              pauseHostTimeNanos: pauseHostTimeNanos.value,
              takeFrameCount: takeFrameCount.value,
              inputDeviceStopped: inputDeviceStopped.value != 0,
              fileFrameCount: fileFrameCounts[i],
              mirrorFrameCount: mirrorFrameCounts[i],
              writerOverflowFrames: writerOverflowFrames[i],
              writerSilenceFrames: writerSilenceFrames[i],
              writerFailed: writerFailed[i] != 0,
              flushed: flushed[i] != 0,
            ),
            growable: false,
          ),
  );
});

SoLoudCaptureMultiStopResult _stopCaptureMultiV4(
  List<String> paths,
  List<String?> mirrorPaths,
) => using((arena) {
  final sampleRate = arena<ffi.UnsignedInt>();
  final frameCount = arena<ffi.Uint64>();
  final sessionStartHostTimeNanos = arena<ffi.Uint64>();
  final captureStartHostTimeNanos = arena<ffi.Uint64>();
  final firstInputBufferHostTimeNanos = arena<ffi.Uint64>();
  final firstInputBufferFrameIndex = arena<ffi.Uint64>();
  final captureStopHostTimeNanos = arena<ffi.Uint64>();
  final laneCount = arena<ffi.UnsignedInt>();
  final channels = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final laneFrameCounts = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final mirrorFormats = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final mirrorSucceeded = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final mirrorFrameCounts = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerOverflowFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerSilenceFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerFailed = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  _checkCaptureError(
    native.stopCaptureMultiV4(
      studioMaxCaptureLanes,
      sampleRate,
      frameCount,
      sessionStartHostTimeNanos,
      captureStartHostTimeNanos,
      firstInputBufferHostTimeNanos,
      firstInputBufferFrameIndex,
      captureStopHostTimeNanos,
      laneCount,
      channels,
      laneFrameCounts,
      mirrorFormats,
      mirrorSucceeded,
      mirrorFrameCounts,
      writerOverflowFrames,
      writerSilenceFrames,
      writerFailed,
    ),
  );
  return (
    frameCount: frameCount.value,
    lanes: List.generate(
      laneCount.value,
      (i) => SoLoudCaptureStopResult(
        path: i < paths.length ? paths[i] : '',
        mirrorPath: i < mirrorPaths.length ? mirrorPaths[i] : null,
        sampleRate: sampleRate.value,
        channels: channels[i],
        frameCount: laneFrameCounts[i],
        duration: Duration(
          microseconds:
              (laneFrameCounts[i] *
                      Duration.microsecondsPerSecond /
                      sampleRate.value)
                  .round(),
        ),
        sessionStartHostTimeNanos: sessionStartHostTimeNanos.value,
        captureStartHostTimeNanos: captureStartHostTimeNanos.value,
        firstInputBufferHostTimeNanos: firstInputBufferHostTimeNanos.value == 0
            ? null
            : firstInputBufferHostTimeNanos.value,
        firstInputBufferFrameIndex: firstInputBufferHostTimeNanos.value == 0
            ? null
            : firstInputBufferFrameIndex.value,
        captureStopHostTimeNanos: captureStopHostTimeNanos.value,
        mirrorFormat: soLoudCaptureMirrorFormatFromValue(mirrorFormats[i]),
        mirrorSucceeded: mirrorSucceeded[i] != 0,
        mirrorFrameCount: mirrorFrameCounts[i],
        writerOverflowFrames: writerOverflowFrames[i],
        writerSilenceFrames: writerSilenceFrames[i],
        writerFailed: writerFailed[i] != 0,
      ),
      growable: false,
    ),
  );
});

List<SoLoudCaptureLevelSnapshot> _getCaptureLevelSnapshotsMultiV4() =>
    using((arena) {
      final frameCount = arena<ffi.Uint64>();
      final laneCount = arena<ffi.UnsignedInt>();
      final currentPeaks = arena<ffi.Float>(studioMaxCaptureLanes);
      final currentRmss = arena<ffi.Float>(studioMaxCaptureLanes);
      final peaksSinceLastRead = arena<ffi.Float>(studioMaxCaptureLanes);
      final heldPeaks = arena<ffi.Float>(studioMaxCaptureLanes);
      _checkCaptureError(
        native.getCaptureLevelSnapshotsMultiV4(
          studioMaxCaptureLanes,
          frameCount,
          laneCount,
          currentPeaks,
          currentRmss,
          peaksSinceLastRead,
          heldPeaks,
        ),
      );
      return List.generate(
        laneCount.value,
        (i) => SoLoudCaptureLevelSnapshot(
          currentPeak: currentPeaks[i],
          currentRms: currentRmss[i],
          peakSinceLastRead: peaksSinceLastRead[i],
          heldPeak: heldPeaks[i],
          frameCount: frameCount.value,
        ),
        growable: false,
      );
    });

List<SoLoudCaptureHealth> _getCaptureHealthMultiV4() => using((arena) {
  final laneCount = arena<ffi.UnsignedInt>();
  final writtenFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final overflowFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final silenceFrames = arena<ffi.Uint64>(studioMaxCaptureLanes);
  final writerFailed = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final mirrorActive = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  final mirrorFailed = arena<ffi.UnsignedInt>(studioMaxCaptureLanes);
  _checkCaptureError(
    native.getCaptureHealthMultiV4(
      studioMaxCaptureLanes,
      laneCount,
      writtenFrames,
      overflowFrames,
      silenceFrames,
      writerFailed,
      mirrorActive,
      mirrorFailed,
    ),
  );
  return List.generate(
    laneCount.value,
    (i) => SoLoudCaptureHealth(
      writtenFrames: writtenFrames[i],
      overflowFrames: overflowFrames[i],
      silenceFrames: silenceFrames[i],
      writerFailed: writerFailed[i] != 0,
      mirrorActive: mirrorActive[i] != 0,
      mirrorFailed: mirrorFailed[i] != 0,
    ),
    growable: false,
  );
});
