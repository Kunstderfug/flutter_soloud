// The fork's capture pause and resume with the real engine and the default
// input device: one continuous take with nothing written for the paused
// time, the files flushed at pause, stop and cancel while paused, wrong-state
// errors, and playback on the engine going on through a pause. See
// FORK_MAINTENANCE.md.
@Tags(['device'])
@TestOn('vm')
library;

import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

const _rate = 48000;
const _channels = 2;
const _bytesPerFrame = _channels * 4;

late Directory _dir;
var _fileIndex = 0;

({String wav, String flac}) _paths() {
  _fileIndex++;
  return (
    wav: '${_dir.path}/take_$_fileIndex.wav',
    flac: '${_dir.path}/take_$_fileIndex.flac',
  );
}

/// Byte offset of the WAV `data` chunk's samples, and the frame count its
/// header gives.
({int offset, int headerFrames}) _wavData(Uint8List bytes) {
  final view = ByteData.sublistView(bytes);
  var pos = 12;
  while (pos + 8 <= bytes.length) {
    final id = String.fromCharCodes(bytes.sublist(pos, pos + 4));
    final size = view.getUint32(pos + 4, Endian.little);
    if (id == 'data') {
      return (offset: pos + 8, headerFrames: size ~/ _bytesPerFrame);
    }
    pos += 8 + size + (size.isOdd ? 1 : 0);
  }
  throw StateError('no data chunk');
}

/// Frames written to the WAV file so far, from its length.
int _wavFramesOnDisk(String path) {
  final bytes = File(path).readAsBytesSync();
  return (bytes.length - _wavData(bytes).offset) ~/ _bytesPerFrame;
}

/// Total samples per channel in a FLAC file's STREAMINFO.
int _flacFrames(String path) {
  final b = File(path).readAsBytesSync();
  expect(String.fromCharCodes(b.sublist(0, 4)), 'fLaC');
  // STREAMINFO data starts at 8; the 36-bit total sits in its bytes 13..17.
  const s = 8;
  return ((b[s + 13] & 0x0f) << 32) |
      (b[s + 14] << 24) |
      (b[s + 15] << 16) |
      (b[s + 16] << 8) |
      b[s + 17];
}

SoLoudCaptureStartResult _start(({String wav, String flac}) p) {
  final start = SoLoud.instance.startCapture(
    p.wav,
    mirrorPath: p.flac,
    mirrorFormat: SoLoudCaptureMirrorFormat.flac,
    mirrorBitsPerSample: 24,
  );
  expect(start.mirrorActive, isTrue);
  expect(start.sampleRate, _rate);
  expect(start.channels, _channels);
  return start;
}

/// Waits until the take holds more than [frames] frames.
Future<void> _waitForInput(int frames) async {
  final deadline = DateTime.now().add(const Duration(seconds: 5));
  while (SoLoud.instance.captureClockSnapshot().inputDeviceFrame <= frames) {
    if (DateTime.now().isAfter(deadline)) {
      fail('no input from the default capture device');
    }
    await Future<void>.delayed(const Duration(milliseconds: 10));
  }
}

Future<void> _sleep(int ms) => Future<void>.delayed(Duration(milliseconds: ms));

Matcher _controlError(CaptureControlResult result) =>
    isA<SoLoudCaptureControlException>().having(
      (e) => e.result,
      'result',
      result,
    );

void main() {
  setUpEngineTests();
  setUpAll(() {
    _dir = Directory.systemTemp.createTempSync('capture_pause');
  });
  tearDownAll(() {
    if (_dir.existsSync()) _dir.deleteSync(recursive: true);
  });
  tearDown(() {
    if (SoLoud.instance.isInitialized && SoLoud.instance.isCaptureRecording) {
      SoLoud.instance.cancelCapture();
    }
  });

  test('pause and resume make one continuous take with no padding', () async {
    final soloud = SoLoud.instance;
    final p = _paths();
    _start(p);
    await _waitForInput(0);
    await _sleep(300);

    final pause = soloud.pauseCapture();
    expect(pause.flushed, isTrue);
    expect(pause.inputDeviceStopped, isTrue);
    expect(pause.writerFailed, isFalse);
    expect(pause.takeFrameCount, greaterThan(0));
    // Flushed: the file holds every frame of the take so far.
    expect(pause.fileFrameCount, pause.takeFrameCount);
    expect(_wavFramesOnDisk(p.wav), pause.fileFrameCount);
    // The FLAC encoder got the same frames (some may still sit in its
    // block buffer until stop).
    expect(pause.mirrorFrameCount, pause.fileFrameCount);
    final atPause = File(p.wav).readAsBytesSync();

    final paused = soloud.captureClockSnapshot();
    expect(paused.paused, isTrue);
    expect(paused.pauseCount, 1);
    expect(paused.lastPauseHostTimeNanos, pause.pauseHostTimeNanos);
    expect(paused.inputDeviceFrame, pause.takeFrameCount);
    final level = soloud.captureLevelSnapshot();
    expect(level.currentPeak, 0);
    expect(level.currentRms, 0);
    expect(level.peakSinceLastRead, 0);

    await _sleep(500);
    final later = soloud.captureClockSnapshot();
    expect(later.inputDeviceFrame, pause.takeFrameCount);
    expect(later.estimatedFrame, paused.estimatedFrame);
    expect(later.pausedNanos, greaterThanOrEqualTo(500 * 1000000));
    expect(_wavFramesOnDisk(p.wav), pause.fileFrameCount);

    final resume = soloud.resumeCapture();
    expect(resume.resumeFrameIndex, pause.takeFrameCount);
    expect(resume.inputDeviceStarted, isTrue);
    expect(
      resume.pausedNanos,
      resume.resumeHostTimeNanos - pause.pauseHostTimeNanos,
    );
    await _waitForInput(resume.resumeFrameIndex);
    await _sleep(300);
    final running = soloud.captureClockSnapshot();
    expect(running.paused, isFalse);
    expect(running.pausedNanos, resume.pausedNanos);
    expect(running.lastResumeHostTimeNanos, resume.resumeHostTimeNanos);
    expect(
      running.lastResumeFirstInputHostTimeNanos,
      greaterThanOrEqualTo(resume.resumeHostTimeNanos),
    );

    final stop = soloud.stopCapture();
    expect(stop.writerFailed, isFalse);
    expect(stop.writerSilenceFrames, 0);
    final bytes = File(p.wav).readAsBytesSync();
    final data = _wavData(bytes);
    expect(stop.frameCount, data.headerFrames);
    expect((bytes.length - data.offset) ~/ _bytesPerFrame, stop.frameCount);
    expect(stop.mirrorSucceeded, isTrue);
    expect(stop.mirrorFrameCount, stop.frameCount);
    expect(_flacFrames(p.flac), stop.frameCount);

    // Continuous: the frames before the pause are unchanged, and the take
    // goes on after them.
    final prePause = pause.fileFrameCount * _bytesPerFrame;
    expect(
      bytes.sublist(data.offset, data.offset + prePause),
      atPause.sublist(data.offset, data.offset + prePause),
    );
    expect(stop.frameCount, greaterThan(pause.fileFrameCount));
    // Not asserted, since a machine without microphone access records
    // silence: shows whether real input was captured.
    final samples = Float32List.sublistView(bytes, data.offset);
    var peak = 0.0;
    for (final v in samples) {
      if (v.abs() > peak) peak = v.abs();
    }
    // ignore: avoid_print
    print('capture pause test: take peak $peak over ${stop.frameCount} frames');

    // No padding: the take is no longer than the time spent recording, and
    // clearly shorter than the time with the pause.
    final recordingNanos =
        stop.captureStopHostTimeNanos -
        stop.captureStartHostTimeNanos -
        resume.pausedNanos;
    final takeNanos = stop.frameCount * 1000000000 ~/ _rate;
    expect(takeNanos, lessThanOrEqualTo(recordingNanos + 50 * 1000000));
    expect(
      takeNanos,
      lessThan(
        stop.captureStopHostTimeNanos -
            stop.captureStartHostTimeNanos -
            400 * 1000000,
      ),
    );
  });

  test('two pauses add up, and a pause before any input works', () async {
    final soloud = SoLoud.instance;
    final p = _paths();
    _start(p);
    final early = soloud.pauseCapture();
    expect(early.takeFrameCount, early.fileFrameCount);
    final r1 = soloud.resumeCapture();
    expect(r1.resumeFrameIndex, early.takeFrameCount);
    await _waitForInput(r1.resumeFrameIndex);
    await _sleep(200);
    final p2 = soloud.pauseCapture();
    await _sleep(200);
    final r2 = soloud.resumeCapture();
    expect(r2.resumeFrameIndex, p2.takeFrameCount);
    expect(
      r2.pausedNanos,
      (r1.resumeHostTimeNanos - early.pauseHostTimeNanos) +
          (r2.resumeHostTimeNanos - p2.pauseHostTimeNanos),
    );
    expect(soloud.captureClockSnapshot().pauseCount, 2);
    await _waitForInput(r2.resumeFrameIndex);
    final stop = soloud.stopCapture();
    expect(
      _wavData(File(p.wav).readAsBytesSync()).headerFrames,
      stop.frameCount,
    );
    expect(_flacFrames(p.flac), stop.frameCount);
  });

  test('stop while paused finalizes both files at the pause', () async {
    final soloud = SoLoud.instance;
    final p = _paths();
    _start(p);
    await _waitForInput(0);
    await _sleep(200);
    final pause = soloud.pauseCapture();
    await _sleep(200);
    final stop = soloud.stopCapture();
    expect(soloud.isCaptureRecording, isFalse);
    expect(stop.frameCount, pause.takeFrameCount);
    final bytes = File(p.wav).readAsBytesSync();
    final data = _wavData(bytes);
    expect(data.headerFrames, stop.frameCount);
    expect((bytes.length - data.offset) ~/ _bytesPerFrame, stop.frameCount);
    expect(stop.mirrorSucceeded, isTrue);
    expect(_flacFrames(p.flac), stop.frameCount);
    expect(
      soloud.pauseCapture,
      throwsA(_controlError(CaptureControlResult.notRecording)),
    );
  });

  test('cancel while paused removes the take and allows a new one', () async {
    final soloud = SoLoud.instance;
    final p = _paths();
    _start(p);
    await _waitForInput(0);
    soloud
      ..pauseCapture()
      ..cancelCapture();
    expect(soloud.isCaptureRecording, isFalse);
    expect(File(p.wav).existsSync(), isFalse);
    expect(File(p.flac).existsSync(), isFalse);

    final next = _paths();
    _start(next);
    await _waitForInput(0);
    final stop = soloud.stopCapture();
    expect(stop.frameCount, greaterThan(0));
    expect(soloud.captureClockSnapshot, throwsA(isA<SoLoudException>()));
  });

  test('input latency is reported only during a session', () async {
    final soloud = SoLoud.instance;
    expect(soloud.captureInputLatency(), isNull);

    final p = _paths();
    _start(p);
    await _waitForInput(0);
    final running = soloud.captureInputLatency();
    // Core Audio always reports it; WASAPI may not, other back ends never.
    if (Platform.isMacOS || Platform.isIOS) {
      expect(running, isNotNull);
    }
    if (running != null) {
      expect(running, greaterThan(Duration.zero));
      expect(running, lessThan(const Duration(seconds: 1)));
    }
    soloud.pauseCapture();
    expect(soloud.captureInputLatency(), running);
    soloud.stopCapture();
    expect(soloud.captureInputLatency(), isNull);
  });

  test('wrong-state calls throw and change nothing', () async {
    final soloud = SoLoud.instance;
    expect(
      soloud.pauseCapture,
      throwsA(_controlError(CaptureControlResult.notRecording)),
    );
    expect(
      soloud.resumeCapture,
      throwsA(_controlError(CaptureControlResult.notRecording)),
    );

    final p = _paths();
    _start(p);
    await _waitForInput(0);
    expect(
      soloud.resumeCapture,
      throwsA(_controlError(CaptureControlResult.notPaused)),
    );
    expect(soloud.captureClockSnapshot().paused, isFalse);
    final pause = soloud.pauseCapture();
    expect(
      soloud.pauseCapture,
      throwsA(_controlError(CaptureControlResult.alreadyPaused)),
    );
    final snapshot = soloud.captureClockSnapshot();
    expect(snapshot.paused, isTrue);
    expect(snapshot.pauseCount, 1);
    expect(snapshot.lastPauseHostTimeNanos, pause.pauseHostTimeNanos);
    expect(snapshot.inputDeviceFrame, pause.takeFrameCount);
    soloud
      ..resumeCapture()
      ..stopCapture()
      ..deinit();
    expect(
      soloud.pauseCapture,
      throwsA(
        isA<SoLoudCppException>().having(
          (e) => e is SoLoudCaptureControlException,
          'control exception',
          isFalse,
        ),
      ),
    );
  });

  test('playback on the engine goes on through a capture pause', () async {
    final soloud = SoLoud.instance;
    final sine = await loadSine(duration: const Duration(seconds: 5));
    final p = _paths();
    final start = soloud.startCaptureAndPlay(
      p.wav,
      sine,
      mirrorPath: p.flac,
      mirrorFormat: SoLoudCaptureMirrorFormat.flac,
      mirrorBitsPerSample: 24,
    );
    final handle = SoundHandle(start.handle);
    await _waitForInput(0);
    await _sleep(200);
    final before = soloud.getPosition(handle);
    final pause = soloud.pauseCapture();
    expect(pause.inputDeviceStopped, isTrue);
    await _sleep(400);
    expect(soloud.getIsValidVoiceHandle(handle), isTrue);
    expect(soloud.getPause(handle), isFalse);
    final during = soloud.getPosition(handle);
    expect(
      during - before,
      greaterThanOrEqualTo(const Duration(milliseconds: 300)),
    );
    soloud.resumeCapture();
    await _sleep(200);
    expect(soloud.getPosition(handle), greaterThan(during));
    final stop = soloud.stopCapture();
    expect(_flacFrames(p.flac), stop.frameCount);
    await soloud.stop(handle);
  });
}
