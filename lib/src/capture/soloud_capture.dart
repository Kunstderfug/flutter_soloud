import 'package:flutter_soloud/src/exceptions/exceptions.dart';
import 'package:flutter_soloud/src/fork/fork_enums.dart';
import 'package:flutter_soloud/src/soloud.dart';
import 'package:meta/meta.dart';

/// Maximum number of input lanes in one native capture session.
const studioMaxCaptureLanes = 16;

/// One independent WAV and meter routed from a shared input device.
final class SoLoudCaptureLane {
  /// Paths are ignored during fileless listening.
  const SoLoudCaptureLane({
    required this.inputChannelOffset,
    this.channels = 1,
    this.inputGainDb = 0,
    this.path = '',
    this.mirrorPath,
  });

  /// First hardware input, zero based. Stereo starts on an even index.
  final int inputChannelOffset;

  /// One for mono or two for stereo.
  final int channels;

  /// Gain applied before metering, monitoring and writing.
  final double inputGainDb;

  /// New WAV destination for recording.
  final String path;

  /// New sidecar destination when mirroring.
  final String? mirrorPath;
}

/// Accepted device frames and the files actually written, in request order.
typedef SoLoudCaptureMultiStopResult = ({
  int frameCount,
  List<SoLoudCaptureStopResult> lanes,
});

/// Native capture mirror formats supported by SoLoud capture.
///
/// Encoder availability is build-dependent. Check
/// [SoLoudCaptureStartResult.mirrorActive] after starting capture. Native
/// builds compile WavPack through `hook/build.dart`; the web WASM build
/// defines `NO_WAVPACK_LIBS` and does not expose input capture.
enum SoLoudCaptureMirrorFormat {
  /// No native sidecar encoder.
  none,

  /// Native FLAC sidecar encoder.
  flac,

  /// Native WavPack sidecar encoder.
  wavPack,

  /// Native Ogg Opus sidecar encoder for V2 and V3 recording.
  /// The original capture calls leave this mirror out.
  opus,
}

/// Resolve a native integer mirror format value.
SoLoudCaptureMirrorFormat soLoudCaptureMirrorFormatFromValue(int value) {
  if (value < 0 || value >= SoLoudCaptureMirrorFormat.values.length) {
    return SoLoudCaptureMirrorFormat.none;
  }
  return SoLoudCaptureMirrorFormat.values[value];
}

/// Result returned after the native miniaudio capture device starts.
final class SoLoudCaptureStartResult {
  /// Create a native capture start result.
  const SoLoudCaptureStartResult({
    required this.path,
    required this.sampleRate,
    required this.channels,
    required this.bufferSizeFrames,
    required this.sessionStartHostTimeNanos,
    required this.captureStartHostTimeNanos,
    this.mirrorPath,
    this.mirrorFormat = SoLoudCaptureMirrorFormat.none,
    this.mirrorBitsPerSample = 0,
    this.mirrorActive = false,
  });

  /// Destination WAV path, empty for [SoLoud.startCaptureListenV3].
  final String path;

  /// Actual native capture sample rate.
  final int sampleRate;

  /// Actual native capture channel count.
  final int channels;

  /// Requested native period size.
  final int bufferSizeFrames;

  /// Monotonic clock timestamp used as this capture session's origin.
  final int sessionStartHostTimeNanos;

  /// Monotonic clock timestamp captured after the native device started.
  final int captureStartHostTimeNanos;

  /// Native sidecar mirror path, if requested.
  final String? mirrorPath;

  /// Native sidecar mirror format.
  final SoLoudCaptureMirrorFormat mirrorFormat;

  /// Native sidecar mirror bit depth.
  final int mirrorBitsPerSample;

  /// Whether native capture accepted and started the sidecar mirror.
  ///
  /// A requested encoder can be unavailable in a particular platform build;
  /// the WAV safety recording still starts and this value is then `false`.
  final bool mirrorActive;

  /// Capture-start timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot get captureStartClock =>
      SoLoudCaptureClockSnapshot(
        hostTimeNanos: captureStartHostTimeNanos,
        sessionStartHostTimeNanos: sessionStartHostTimeNanos,
        sampleRate: sampleRate,
        inputDeviceFrame: 0,
      );
}

/// Result returned after native capture and playback start together.
final class SoLoudCapturePlaybackStartResult {
  /// Create a coordinated native capture/playback start result.
  const SoLoudCapturePlaybackStartResult({
    required this.path,
    required this.handle,
    required this.sampleRate,
    required this.channels,
    required this.bufferSizeFrames,
    required this.sessionStartHostTimeNanos,
    required this.captureStartHostTimeNanos,
    required this.playbackStartHostTimeNanos,
    this.mirrorPath,
    this.mirrorFormat = SoLoudCaptureMirrorFormat.none,
    this.mirrorBitsPerSample = 0,
    this.mirrorActive = false,
  });

  /// Destination WAV path.
  final String path;

  /// New SoLoud playback handle.
  final int handle;

  /// Actual native capture sample rate.
  final int sampleRate;

  /// Actual native capture channel count.
  final int channels;

  /// Requested native period size.
  final int bufferSizeFrames;

  /// Monotonic clock timestamp used as this coordinated session's origin.
  final int sessionStartHostTimeNanos;

  /// Monotonic clock timestamp captured after the native capture device starts.
  final int captureStartHostTimeNanos;

  /// Monotonic clock timestamp captured after the SoLoud voice is unpaused.
  final int playbackStartHostTimeNanos;

  /// Native sidecar mirror path, if requested.
  final String? mirrorPath;

  /// Native sidecar mirror format.
  final SoLoudCaptureMirrorFormat mirrorFormat;

  /// Native sidecar mirror bit depth.
  final int mirrorBitsPerSample;

  /// Whether native capture accepted and started the sidecar mirror.
  ///
  /// A requested encoder can be unavailable in a particular platform build;
  /// the WAV safety recording still starts and this value is then `false`.
  final bool mirrorActive;

  /// Capture-start timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot get captureStartClock =>
      SoLoudCaptureClockSnapshot(
        hostTimeNanos: captureStartHostTimeNanos,
        sessionStartHostTimeNanos: sessionStartHostTimeNanos,
        sampleRate: sampleRate,
        inputDeviceFrame: 0,
      );

  /// Playback-start timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot get playbackStartClock =>
      SoLoudCaptureClockSnapshot(
        hostTimeNanos: playbackStartHostTimeNanos,
        sessionStartHostTimeNanos: sessionStartHostTimeNanos,
        sampleRate: sampleRate,
        inputDeviceFrame: 0,
      );
}

/// Result returned after the native miniaudio capture device stops.
final class SoLoudCaptureStopResult {
  /// Create a native capture stop result.
  const SoLoudCaptureStopResult({
    required this.path,
    required this.sampleRate,
    required this.channels,
    required this.frameCount,
    required this.duration,
    required this.sessionStartHostTimeNanos,
    required this.captureStartHostTimeNanos,
    required this.captureStopHostTimeNanos,
    this.firstInputBufferHostTimeNanos,
    this.firstInputBufferFrameIndex,
    this.mirrorPath,
    this.mirrorFormat = SoLoudCaptureMirrorFormat.none,
    this.mirrorSucceeded = false,
    this.mirrorFrameCount = 0,
    this.writerOverflowFrames = 0,
    this.writerSilenceFrames = 0,
    this.writerFailed = false,
  });

  /// Destination WAV path, empty for [SoLoud.startCaptureListenV3].
  final String path;

  /// Actual native capture sample rate.
  final int sampleRate;

  /// Actual native capture channel count.
  final int channels;

  /// Number of captured PCM frames.
  final int frameCount;

  /// Duration resolved from [frameCount] and [sampleRate].
  final Duration duration;

  /// Monotonic clock timestamp used as this capture session's origin.
  final int sessionStartHostTimeNanos;

  /// Monotonic clock timestamp captured after the native device started.
  final int captureStartHostTimeNanos;

  /// Monotonic clock timestamp of the first native input callback, if any.
  final int? firstInputBufferHostTimeNanos;

  /// Captured input frame index at the first native input callback.
  final int? firstInputBufferFrameIndex;

  /// Monotonic clock timestamp captured after the native device stopped.
  final int captureStopHostTimeNanos;

  /// Native sidecar mirror path, if one was requested.
  final String? mirrorPath;

  /// Native sidecar mirror format.
  final SoLoudCaptureMirrorFormat mirrorFormat;

  /// Whether the native sidecar mirror finalized successfully.
  final bool mirrorSucceeded;

  /// Number of frames accepted by the native sidecar mirror.
  final int mirrorFrameCount;

  /// Number of capture frames that could not fit in the writer ring.
  final int writerOverflowFrames;

  /// Number of silence frames inserted to preserve duration after overflow.
  final int writerSilenceFrames;

  /// Whether the asynchronous capture writer reported a WAV write failure.
  final bool writerFailed;

  /// Capture-start timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot get captureStartClock =>
      SoLoudCaptureClockSnapshot(
        hostTimeNanos: captureStartHostTimeNanos,
        sessionStartHostTimeNanos: sessionStartHostTimeNanos,
        sampleRate: sampleRate,
        inputDeviceFrame: 0,
      );

  /// First-input-buffer timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot? get firstInputBufferClock {
    final hostTime = firstInputBufferHostTimeNanos;
    if (hostTime == null) {
      return null;
    }
    return SoLoudCaptureClockSnapshot(
      hostTimeNanos: hostTime,
      sessionStartHostTimeNanos: sessionStartHostTimeNanos,
      sampleRate: sampleRate,
      inputDeviceFrame: firstInputBufferFrameIndex ?? 0,
    );
  }

  /// Capture-stop timestamp expressed as a reusable clock snapshot.
  SoLoudCaptureClockSnapshot get captureStopClock => SoLoudCaptureClockSnapshot(
    hostTimeNanos: captureStopHostTimeNanos,
    sessionStartHostTimeNanos: sessionStartHostTimeNanos,
    sampleRate: sampleRate,
    inputDeviceFrame: frameCount,
  );
}

/// A clock snapshot from the active miniaudio capture session.
///
/// Every host time here is on the same monotonic clock as the start, stop,
/// pause and resume results.
final class SoLoudCaptureClockSnapshot {
  /// Create a native capture clock snapshot.
  const SoLoudCaptureClockSnapshot({
    required this.hostTimeNanos,
    required this.sessionStartHostTimeNanos,
    required this.sampleRate,
    required this.inputDeviceFrame,
    this.paused = false,
    this.pausedNanos = 0,
    this.pauseCount = 0,
    this.lastPauseHostTimeNanos = 0,
    this.lastResumeHostTimeNanos = 0,
    this.lastResumeFirstInputHostTimeNanos = 0,
    this.lastInputBufferEndFrame = 0,
    this.lastInputBufferHostTimeNanos = 0,
  });

  /// Current monotonic clock timestamp.
  final int hostTimeNanos;

  /// Session origin used to derive [sessionElapsedNanos].
  final int sessionStartHostTimeNanos;

  /// Capture sample rate used for frame estimates.
  final int sampleRate;

  /// Number of input frames the take holds at [hostTimeNanos].
  ///
  /// Input arriving while paused is not kept or counted, so this stops
  /// moving during a pause and is always the take's (and the WAV file's)
  /// frame count, never device frames since start.
  final int inputDeviceFrame;

  /// Whether the session is paused at [hostTimeNanos].
  final bool paused;

  /// Paused time so far: every finished pause plus, when [paused], the
  /// current one up to [hostTimeNanos]. 0 if the session was never paused.
  final int pausedNanos;

  /// How many times the session has been paused.
  final int pauseCount;

  /// Host time of the latest pause; 0 if never paused.
  final int lastPauseHostTimeNanos;

  /// Host time of the latest resume; 0 if never resumed.
  final int lastResumeHostTimeNanos;

  /// Host time of the first input buffer after the latest resume, or 0 until
  /// it arrives (or if never resumed). Its first frame is the take frame
  /// [SoLoudCaptureResumeResult.resumeFrameIndex] returned.
  final int lastResumeFirstInputHostTimeNanos;

  /// The take frame count right after the latest kept input buffer; 0 until
  /// the first buffer.
  ///
  /// It pairs with [lastInputBufferHostTimeNanos]: both are read together,
  /// so they always describe the same buffer. It never exceeds
  /// [inputDeviceFrame] in the same snapshot.
  ///
  /// Input arriving while paused is not kept, so after a resume the pair
  /// still describes the last buffer before the pause until a new buffer
  /// arrives. A [lastInputBufferEndFrame] that does not exceed
  /// [SoLoudCaptureResumeResult.resumeFrameIndex] means no buffer has
  /// arrived since the resume.
  final int lastInputBufferEndFrame;

  /// The host time (same clock as [hostTimeNanos]) read when the buffer
  /// ending at [lastInputBufferEndFrame] reached the capture callback; 0
  /// until the first buffer.
  ///
  /// A frame counted in [lastInputBufferEndFrame] reached the microphone
  /// `SoLoud.captureInputLatency()` before this host time, so the end of
  /// that buffer (take frame [lastInputBufferEndFrame]) was at the
  /// microphone at about `lastInputBufferHostTimeNanos - captureInputLatency`.
  /// Unlike
  /// [hostTimeNanos] (the read time) this does not drift by the time since
  /// the buffer arrived, which can be anything up to one buffer length.
  final int lastInputBufferHostTimeNanos;

  /// Elapsed nanoseconds since [sessionStartHostTimeNanos], paused time
  /// included.
  int get sessionElapsedNanos {
    final elapsed = hostTimeNanos - sessionStartHostTimeNanos;
    return elapsed < 0 ? 0 : elapsed;
  }

  /// Estimated native frame position at [hostTimeNanos]: the session's
  /// elapsed time without [pausedNanos], in frames. It does not move while
  /// paused, like [inputDeviceFrame].
  int get estimatedFrame {
    if (sampleRate <= 0) {
      return 0;
    }
    final recordingNanos = sessionElapsedNanos - pausedNanos;
    if (recordingNanos <= 0) {
      return 0;
    }
    return (recordingNanos * sampleRate / 1000000000).round();
  }
}

/// What `SoLoud.pauseCapture` did.
///
/// The take keeps every frame up to the pause; nothing is written for the
/// paused time. The WAV file is written out and flushed to disk, its header
/// sizes stay as while recording (they are set at stop), and both files stay
/// open for `SoLoud.resumeCapture` or `SoLoud.stopCapture`.
final class SoLoudCapturePauseResult {
  /// Create a capture pause result.
  const SoLoudCapturePauseResult({
    required this.pauseHostTimeNanos,
    required this.takeFrameCount,
    required this.fileFrameCount,
    required this.mirrorFrameCount,
    required this.writerOverflowFrames,
    required this.writerSilenceFrames,
    required this.writerFailed,
    required this.flushed,
    required this.inputDeviceStopped,
  });

  /// Host time when input stopped being kept (same clock as
  /// [SoLoudCaptureClockSnapshot.hostTimeNanos]). No later input is in the
  /// take.
  final int pauseHostTimeNanos;

  /// Frames the take holds at the pause. The take resumes at this frame.
  final int takeFrameCount;

  /// Frames in the WAV file on disk after the flush. Equal to
  /// [takeFrameCount] unless [flushed] is false or [writerFailed].
  final int fileFrameCount;

  /// Frames handed to the mirror encoder. The FLAC encoder keeps its last
  /// partial block in memory until stop, so the mirror file on disk can be up
  /// to one block shorter while paused; at stop it matches the WAV.
  final int mirrorFrameCount;

  /// Input frames the writer dropped because its queue was full (each one
  /// replaced by a silent frame), since the take started.
  final int writerOverflowFrames;

  /// Silent frames written for those dropped frames, since the take started.
  final int writerSilenceFrames;

  /// Whether writing the WAV file has failed.
  final bool writerFailed;

  /// Whether every queued frame reached the WAV file and was flushed.
  final bool flushed;

  /// Whether the input device was stopped, releasing the microphone. When
  /// false the device keeps running and its input is dropped.
  final bool inputDeviceStopped;

  /// [takeFrameCount] at [sampleRate], as a duration.
  Duration takeDuration(int sampleRate) => sampleRate <= 0
      ? Duration.zero
      : Duration(microseconds: takeFrameCount * 1000000 ~/ sampleRate);
}

/// What `SoLoud.resumeCapture` did.
final class SoLoudCaptureResumeResult {
  /// Create a capture resume result.
  const SoLoudCaptureResumeResult({
    required this.resumeHostTimeNanos,
    required this.resumeFrameIndex,
    required this.pausedNanos,
    required this.inputDeviceStarted,
  });

  /// Host time of the resume call, before the input device started again
  /// (same clock as [SoLoudCaptureClockSnapshot.hostTimeNanos]). The first
  /// input after it arrives a little later; read
  /// [SoLoudCaptureClockSnapshot.lastResumeFirstInputHostTimeNanos].
  final int resumeHostTimeNanos;

  /// Take frame where the first input after this resume is written: the
  /// frame count at the pause.
  final int resumeFrameIndex;

  /// Total paused time so far, this pause included.
  final int pausedNanos;

  /// Whether the input device had to be started again.
  final bool inputDeviceStarted;
}

/// Thrown by `SoLoud.pauseCapture` and `SoLoud.resumeCapture` when the
/// session is in the wrong state or the input device would not start again.
/// Nothing changed, except that after [CaptureControlResult.deviceFailed] the
/// session stays paused.
class SoLoudCaptureControlException extends SoLoudCppException {
  /// Creates a new [SoLoudCaptureControlException].
  const SoLoudCaptureControlException(this.result, [super.message]);

  /// Why the call did nothing.
  final CaptureControlResult result;

  @override
  String get description => switch (result) {
    CaptureControlResult.invalidParameter =>
      'Invalid lane outputs. Use pauseCaptureMultiV4 for multiple lanes.',
    CaptureControlResult.notRecording => 'No capture session is recording.',
    CaptureControlResult.alreadyPaused =>
      'The capture session is already paused.',
    CaptureControlResult.notPaused => 'The capture session is not paused.',
    CaptureControlResult.deviceFailed =>
      'The input device would not start again; the capture session is '
          'still paused.',
    _ => 'Capture pause or resume failed: ${result.name}.',
  };
}

/// A live input-level snapshot from the active miniaudio capture session.
final class SoLoudCaptureLevelSnapshot {
  /// Create a live capture level snapshot.
  const SoLoudCaptureLevelSnapshot({
    required this.currentPeak,
    required this.currentRms,
    required this.peakSinceLastRead,
    required this.heldPeak,
    required this.frameCount,
  });

  /// Peak absolute sample value from the most recent input callback.
  final double currentPeak;

  /// RMS level from the most recent input callback.
  final double currentRms;

  /// Peak absolute sample value seen since the previous snapshot read.
  final double peakSinceLastRead;

  /// Highest absolute sample value seen during this capture session.
  final double heldPeak;

  /// Number of captured input frames at the time of the snapshot.
  final int frameCount;
}

/// Whether the input is played live on the output device, and for which output
/// (`SoLoud.captureMonitorState()`).
@immutable
final class SoLoudCaptureMonitorState {
  /// Create a monitor state.
  const SoLoudCaptureMonitorState({
    required this.routeGeneration,
    required this.enabled,
    required this.volume,
    this.outputDeviceId = 0,
  });

  /// Grows each time monitoring is revoked. Pass it to
  /// `SoLoud.setCaptureMonitor()` to turn monitoring on for the output in use
  /// now.
  final int routeGeneration;

  /// Whether the input is being played.
  final bool enabled;

  /// The monitoring volume last set, 0 to 2.
  final double volume;

  /// The output device [routeGeneration] applies to: on macOS its CoreAudio
  /// `AudioObjectID`. The two are read in one step, so this is never the
  /// device of another generation.
  ///
  /// 0 when there is none to report: on every other platform, while the output
  /// is being replaced, rerouted or interrupted, while the take is paused, when
  /// no output device is open, and when the output is not known. Also 0 after
  /// that device was removed, even if macOS goes on playing on the default
  /// output, or after a reroute failed, until the output is changed or opened
  /// again. Treat 0 as an output that must not be monitored on, never as a
  /// device.
  final int outputDeviceId;

  @override
  bool operator ==(Object other) =>
      identical(this, other) ||
      other is SoLoudCaptureMonitorState &&
          other.routeGeneration == routeGeneration &&
          other.enabled == enabled &&
          other.volume == volume &&
          other.outputDeviceId == outputDeviceId;

  @override
  int get hashCode =>
      Object.hash(routeGeneration, enabled, volume, outputDeviceId);

  @override
  String toString() =>
      'SoLoudCaptureMonitorState(routeGeneration: $routeGeneration, '
      'enabled: $enabled, volume: $volume, outputDeviceId: $outputDeviceId)';
}

/// How the running take's files are doing (`SoLoud.captureHealth()`).
final class SoLoudCaptureHealth {
  /// Create a capture health snapshot.
  const SoLoudCaptureHealth({
    required this.writtenFrames,
    required this.overflowFrames,
    required this.silenceFrames,
    required this.writerFailed,
    required this.mirrorActive,
    required this.mirrorFailed,
  });

  /// Frames written to the WAV file so far, [silenceFrames] included.
  final int writtenFrames;

  /// Input frames lost because the disk was too slow and the writer's queue
  /// was full.
  final int overflowFrames;

  /// Silent frames written in place of [overflowFrames] so far, so the take
  /// keeps its timing.
  final int silenceFrames;

  /// Whether a write to the WAV file failed. Stays true for the session.
  final bool writerFailed;

  /// Whether the mirror file is being written.
  final bool mirrorActive;

  /// Whether the mirror could not be started or a write to it failed. The WAV
  /// goes on without it. Stays true for the session, and is false when no
  /// mirror was asked for.
  final bool mirrorFailed;
}
