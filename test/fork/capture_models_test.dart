import 'dart:io';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  group('SoLoud capture models', () {
    test('native mirror values decode safely', () {
      expect(
        soLoudCaptureMirrorFormatFromValue(1),
        SoLoudCaptureMirrorFormat.flac,
      );
      expect(
        soLoudCaptureMirrorFormatFromValue(2),
        SoLoudCaptureMirrorFormat.wavPack,
      );
      expect(
        soLoudCaptureMirrorFormatFromValue(3),
        SoLoudCaptureMirrorFormat.opus,
      );
      expect(
        soLoudCaptureMirrorFormatFromValue(-1),
        SoLoudCaptureMirrorFormat.none,
      );
      expect(
        soLoudCaptureMirrorFormatFromValue(99),
        SoLoudCaptureMirrorFormat.none,
      );
    });

    test('clock snapshots project elapsed time onto capture frames', () {
      const snapshot = SoLoudCaptureClockSnapshot(
        hostTimeNanos: 1_250_000_000,
        sessionStartHostTimeNanos: 1_000_000_000,
        sampleRate: 48000,
        inputDeviceFrame: 11980,
      );
      const beforeOrigin = SoLoudCaptureClockSnapshot(
        hostTimeNanos: 999_000_000,
        sessionStartHostTimeNanos: 1_000_000_000,
        sampleRate: 48000,
        inputDeviceFrame: 0,
      );

      expect(snapshot.sessionElapsedNanos, 250_000_000);
      expect(snapshot.estimatedFrame, 12000);
      expect(beforeOrigin.sessionElapsedNanos, 0);
      expect(beforeOrigin.estimatedFrame, 0);
    });

    test('stop results expose comparable session clocks', () {
      const result = SoLoudCaptureStopResult(
        path: '/tmp/input.wav',
        sampleRate: 48000,
        channels: 2,
        frameCount: 48000,
        duration: Duration(seconds: 1),
        sessionStartHostTimeNanos: 2_000_000_000,
        captureStartHostTimeNanos: 2_010_000_000,
        firstInputBufferHostTimeNanos: 2_012_000_000,
        firstInputBufferFrameIndex: 96,
        captureStopHostTimeNanos: 3_010_000_000,
        writerOverflowFrames: 256,
        writerSilenceFrames: 256,
        writerFailed: true,
      );

      expect(result.captureStartClock.inputDeviceFrame, 0);
      expect(result.firstInputBufferClock?.inputDeviceFrame, 96);
      expect(result.captureStopClock.inputDeviceFrame, 48000);
      expect(result.captureStopClock.sessionElapsedNanos, 1_010_000_000);
      expect(result.writerOverflowFrames, 256);
      expect(result.writerSilenceFrames, 256);
      expect(result.writerFailed, isTrue);
    });

    test('coordinated starts expose capture and playback on one clock', () {
      const result = SoLoudCapturePlaybackStartResult(
        path: '/tmp/input.wav',
        handle: 42,
        sampleRate: 48000,
        channels: 2,
        bufferSizeFrames: 256,
        sessionStartHostTimeNanos: 5_000_000_000,
        captureStartHostTimeNanos: 5_010_000_000,
        playbackStartHostTimeNanos: 5_012_000_000,
      );

      expect(result.captureStartClock.sessionElapsedNanos, 10_000_000);
      expect(result.playbackStartClock.sessionElapsedNanos, 12_000_000);
      expect(result.playbackStartClock.estimatedFrame, 576);
    });

    test('level snapshots preserve current and session diagnostics', () {
      const level = SoLoudCaptureLevelSnapshot(
        currentPeak: 0.5,
        currentRms: 0.25,
        peakSinceLastRead: 0.75,
        heldPeak: 0.9,
        frameCount: 9600,
      );

      expect(level.currentPeak, 0.5);
      expect(level.currentRms, 0.25);
      expect(level.peakSinceLastRead, 0.75);
      expect(level.heldPeak, 0.9);
      expect(level.frameCount, 9600);
    });

    test('health keeps each value in its place', () {
      const health = SoLoudCaptureHealth(
        writtenFrames: 0x200000000,
        overflowFrames: 480,
        silenceFrames: 240,
        writerFailed: false,
        mirrorActive: true,
        mirrorFailed: false,
      );

      expect(health.writtenFrames, 0x200000000);
      expect(health.overflowFrames, 480);
      expect(health.silenceFrames, 240);
      expect(health.writerFailed, isFalse);
      expect(health.mirrorActive, isTrue);
      expect(health.mirrorFailed, isFalse);
    });

    test('monitor state keeps each value in its place', () {
      const state = SoLoudCaptureMonitorState(
        routeGeneration: 0x200000000,
        enabled: true,
        volume: 0.5,
      );

      expect(state.routeGeneration, 0x200000000);
      expect(state.enabled, isTrue);
      expect(state.volume, 0.5);
      // Not given: no device, which allows nothing.
      expect(state.outputDeviceId, 0);
    });

    test('monitor states are equal only when every value is', () {
      SoLoudCaptureMonitorState state({
        int routeGeneration = 3,
        bool enabled = true,
        double volume = 0.5,
        int outputDeviceId = 0xfffffffe,
      }) => SoLoudCaptureMonitorState(
        routeGeneration: routeGeneration,
        enabled: enabled,
        volume: volume,
        outputDeviceId: outputDeviceId,
      );

      expect(state().outputDeviceId, 0xfffffffe);
      expect(state(), state());
      expect(state().hashCode, state().hashCode);
      expect(state(), isNot(state(routeGeneration: 4)));
      expect(state(), isNot(state(enabled: false)));
      expect(state(), isNot(state(volume: 1)));
      expect(state(), isNot(state(outputDeviceId: 0)));
      expect(
        state().toString(),
        'SoLoudCaptureMonitorState(routeGeneration: 3, enabled: true, '
        'volume: 0.5, outputDeviceId: 4294967294)',
      );
    });

    test('clock estimates leave paused time out', () {
      const paused = SoLoudCaptureClockSnapshot(
        hostTimeNanos: 1_750_000_000,
        sessionStartHostTimeNanos: 1_000_000_000,
        sampleRate: 48000,
        inputDeviceFrame: 12000,
        paused: true,
        pausedNanos: 500_000_000,
        pauseCount: 1,
        lastPauseHostTimeNanos: 1_250_000_000,
      );
      expect(paused.sessionElapsedNanos, 750_000_000);
      expect(paused.estimatedFrame, 12000);

      const oddClock = SoLoudCaptureClockSnapshot(
        hostTimeNanos: 1_100_000_000,
        sessionStartHostTimeNanos: 1_000_000_000,
        sampleRate: 48000,
        inputDeviceFrame: 0,
        pausedNanos: 200_000_000,
      );
      expect(oddClock.estimatedFrame, 0);

      const neverPaused = SoLoudCaptureClockSnapshot(
        hostTimeNanos: 2_000_000_000,
        sessionStartHostTimeNanos: 1_000_000_000,
        sampleRate: 48000,
        inputDeviceFrame: 48000,
      );
      expect(neverPaused.paused, isFalse);
      expect(neverPaused.pausedNanos, 0);
      expect(neverPaused.pauseCount, 0);
      expect(neverPaused.estimatedFrame, 48000);
    });

    test('pause results give the take length', () {
      const pause = SoLoudCapturePauseResult(
        pauseHostTimeNanos: 5,
        takeFrameCount: 96000,
        fileFrameCount: 96000,
        mirrorFrameCount: 96000,
        writerOverflowFrames: 0,
        writerSilenceFrames: 0,
        writerFailed: false,
        flushed: true,
        inputDeviceStopped: true,
      );
      expect(pause.takeDuration(48000), const Duration(seconds: 2));
    });
  });

  group('CaptureControlResult', () {
    test('matches the C enum in src/enums.h', () {
      final header = File('src/enums.h').readAsStringSync();
      final body = RegExp(
        r'typedef enum CaptureControlResult\s*\{(.*?)\}',
        dotAll: true,
      ).firstMatch(header)!.group(1)!;
      final c = [
        for (final m in RegExp(
          r'captureControl(\w+)\s*=\s*(\d+)',
        ).allMatches(body.replaceAll(RegExp('//.*'), '')))
          (
            m.group(1)![0].toLowerCase() + m.group(1)!.substring(1),
            int.parse(m.group(2)!),
          ),
      ];
      expect([
        for (final r in CaptureControlResult.values) (r.name, r.value),
      ], c);
    });

    test('maps every native value and rejects unknown ones', () {
      for (final result in CaptureControlResult.values) {
        expect(CaptureControlResult.fromValue(result.value), same(result));
      }
      expect(
        () =>
            CaptureControlResult.fromValue(CaptureControlResult.values.length),
        throwsArgumentError,
      );
    });

    test('control exceptions say why nothing happened', () {
      for (final result in CaptureControlResult.values) {
        final e = SoLoudCaptureControlException(result);
        expect(e, isA<SoLoudException>());
        expect(e.result, result);
        expect(e.description, isNotEmpty);
      }
      expect(
        const SoLoudCaptureControlException(
          CaptureControlResult.alreadyPaused,
        ).description,
        contains('already paused'),
      );
    });
  });
}
