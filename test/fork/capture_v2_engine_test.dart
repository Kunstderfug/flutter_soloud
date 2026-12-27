// startCaptureV2 with the real engine and the default input device: 24-bit
// and float WAVs with FLAC and Opus mirrors through a pause, and refused
// format combinations that leave no file behind.
@Tags(['device'])
@TestOn('vm')
library;

import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

late Directory _dir;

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

/// Total samples per channel in a FLAC file's STREAMINFO.
int _flacFrames(String path) {
  final b = File(path).readAsBytesSync();
  return ((b[21] & 0x0f) << 32) |
      (b[22] << 24) |
      (b[23] << 16) |
      (b[24] << 8) |
      b[25];
}

void main() {
  setUpEngineTests();
  setUpAll(() {
    _dir = Directory.systemTemp.createTempSync('capture_v2');
  });
  tearDownAll(() {
    if (_dir.existsSync()) _dir.deleteSync(recursive: true);
  });
  tearDown(() {
    if (SoLoud.instance.isInitialized && SoLoud.instance.isCaptureRecording) {
      SoLoud.instance.cancelCapture();
    }
  });

  for (final (channels, bits, format) in [
    (Channels.mono, 24, SoLoudCaptureMirrorFormat.opus),
    (Channels.stereo, 24, SoLoudCaptureMirrorFormat.opus),
    (Channels.stereo, 24, SoLoudCaptureMirrorFormat.flac),
    (Channels.stereo, 32, SoLoudCaptureMirrorFormat.opus),
    (Channels.mono, 24, SoLoudCaptureMirrorFormat.none),
  ]) {
    final name = '${channels.name}_${bits}_${format.name}';
    test('$bits-bit ${channels.name} WAV with ${format.name}', () async {
      final soloud = SoLoud.instance;
      final wav = '${_dir.path}/$name.wav';
      final mirrored = format != SoLoudCaptureMirrorFormat.none;
      final mirror = '${_dir.path}/$name.mirror';
      final start = soloud.startCaptureV2(
        wav,
        channels: channels,
        wavBitsPerSample: bits,
        mirrorPath: mirrored ? mirror : null,
        mirrorFormat: format,
      );
      expect(start.sampleRate, 48000);
      expect(start.channels, channels.count);
      expect(start.mirrorFormat, format);
      expect(start.mirrorActive, mirrored);
      await _waitForInput(9600);
      final pause = soloud.pauseCapture();
      expect(pause.flushed, isTrue);
      expect(pause.fileFrameCount, pause.takeFrameCount);
      expect(pause.mirrorFrameCount, mirrored ? pause.takeFrameCount : 0);
      final bytesPerFrame = channels.count * bits ~/ 8;
      expect(
        File(wav).lengthSync(),
        greaterThanOrEqualTo(pause.takeFrameCount * bytesPerFrame),
      );
      final resume = soloud.resumeCapture();
      await _waitForInput(resume.resumeFrameIndex + 9600);
      final stop = soloud.stopCapture();
      expect(stop.writerFailed, isFalse);
      expect(stop.mirrorSucceeded, mirrored);

      final view = ByteData.sublistView(File(wav).readAsBytesSync());
      expect(view.getUint16(20, Endian.little), bits == 24 ? 1 : 3);
      expect(view.getUint16(32, Endian.little), bytesPerFrame);
      expect(view.getUint16(34, Endian.little), bits);
      expect(view.getUint32(4, Endian.little), view.lengthInBytes - 8);
      expect(view.lengthInBytes.isEven, isTrue);
      if (format == SoLoudCaptureMirrorFormat.opus) {
        expect(stop.mirrorFrameCount, stop.frameCount);
        final info = studioCountOpusFrames(mirror);
        expect(info.channels, channels.count);
        expect(info.playableFrames, stop.frameCount);
      } else if (format == SoLoudCaptureMirrorFormat.flac) {
        expect(_flacFrames(mirror), stop.frameCount);
      }
    });
  }

  test('refused formats start nothing and leave no file', () async {
    final soloud = SoLoud.instance;
    final wav = '${_dir.path}/refused.wav';
    final mirror = '${_dir.path}/refused.opus';
    const opus = SoLoudCaptureMirrorFormat.opus;
    for (final start in [
      () => soloud.startCaptureV2(wav, wavBitsPerSample: 16),
      () => soloud.startCaptureV2(wav, channels: Channels.quad),
      () => soloud.startCaptureV2(
        wav,
        sampleRate: 44100,
        mirrorPath: mirror,
        mirrorFormat: opus,
      ),
      () => soloud.startCaptureV2(
        wav,
        mirrorPath: mirror,
        mirrorFormat: opus,
        mirrorBitrate: 1000,
      ),
      () => soloud.startCaptureV2(
        wav,
        mirrorPath: mirror,
        mirrorFormat: SoLoudCaptureMirrorFormat.flac,
        mirrorBitsPerSample: 16,
      ),
    ]) {
      expect(start, throwsA(isA<SoLoudException>()));
      expect(soloud.isCaptureRecording, isFalse);
      expect(File(wav).existsSync(), isFalse);
      expect(File(mirror).existsSync(), isFalse);
    }
    // And the engine still records afterwards.
    soloud.startCaptureV2(wav);
    await _waitForInput(0);
    expect(soloud.stopCapture().frameCount, greaterThan(0));
  });
}
