// startCaptureV2 with the real engine and input device: 24-bit and
// float WAVs with FLAC and Opus mirrors through a pause, recording along
// with playback, and refused formats, paths and numbers that leave no file
// behind and no existing file changed.
@Tags(['device'])
@TestOn('vm')
library;

import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

late Directory _dir;

/// The default input, or the first stereo one when [channels] is stereo and
/// the default is mono. Null when there is none to record that from.
CaptureDevice? _inputFor(Channels channels) {
  final devices = SoLoud.instance.listCaptureDevicesV2();
  bool fits(CaptureDevice device) =>
      channels == Channels.mono || device.nativeChannels != 1;
  return devices.where((d) => d.isDefault && fits(d)).firstOrNull ??
      devices.where(fits).firstOrNull;
}

/// Waits until the take holds more than [frames] frames.
Future<void> _waitForInput(int frames) async {
  final deadline = DateTime.now().add(const Duration(seconds: 5));
  while (SoLoud.instance.captureClockSnapshot().inputDeviceFrame <= frames) {
    if (DateTime.now().isAfter(deadline)) {
      fail('no input from the capture device');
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
      final device = _inputFor(channels);
      if (device == null) {
        markTestSkipped('no ${channels.name} input here');
        return;
      }
      final soloud = SoLoud.instance;
      final wav = '${_dir.path}/$name.wav';
      final mirrored = format != SoLoudCaptureMirrorFormat.none;
      final mirror = '${_dir.path}/$name.mirror';
      final start = soloud.startCaptureV2(
        wav,
        channels: channels,
        device: device,
        wavBitsPerSample: bits,
        mirrorPath: mirrored ? mirror : null,
        mirrorFormat: format,
      );
      expect(start.sampleRate, 48000);
      expect(start.channels, channels.count);
      expect(start.mirrorFormat, format);
      expect(start.mirrorActive, mirrored);
      await _waitForInput(9600);
      // Readers without delete sharing (such as Dart's Windows file open)
      // must be able to inspect the WAV both while recording and while paused.
      expect(File(wav).readAsBytesSync().length, greaterThanOrEqualTo(80));
      final pause = soloud.pauseCapture();
      expect(pause.flushed, isTrue);
      expect(pause.fileFrameCount, pause.takeFrameCount);
      expect(pause.mirrorFrameCount, mirrored ? pause.takeFrameCount : 0);
      final bytesPerFrame = channels.count * bits ~/ 8;
      expect(
        File(wav).readAsBytesSync().length,
        greaterThanOrEqualTo(pause.takeFrameCount * bytesPerFrame),
      );
      final resume = soloud.resumeCapture();
      await _waitForInput(resume.resumeFrameIndex + 9600);
      final stop = soloud.stopCapture();
      expect(stop.writerFailed, isFalse);
      expect(stop.mirrorSucceeded, mirrored);

      final view = ByteData.sublistView(File(wav).readAsBytesSync());
      // The format follows the room left for an RF64's 64-bit sizes.
      expect(view.getUint16(56, Endian.little), bits == 24 ? 1 : 3);
      expect(view.getUint16(68, Endian.little), bytesPerFrame);
      expect(view.getUint16(70, Endian.little), bits);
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
      () => soloud.startCaptureV2(
        wav,
        channels: Channels.mono,
        sampleRate: 96001,
        mirrorPath: mirror,
        mirrorFormat: SoLoudCaptureMirrorFormat.flac,
      ),
    ]) {
      expect(start, throwsA(isA<SoLoudException>()));
      expect(soloud.isCaptureRecording, isFalse);
      expect(File(wav).existsSync(), isFalse);
      expect(File(mirror).existsSync(), isFalse);
    }
    // And the engine still records afterwards.
    soloud.startCaptureV2(wav, channels: Channels.mono);
    await _waitForInput(0);
    expect(soloud.stopCapture().frameCount, greaterThan(0));
  });

  test('stereo on a mono input is refused', () {
    final soloud = SoLoud.instance;
    final mono = soloud
        .listCaptureDevicesV2()
        .where((device) => device.nativeChannels == 1)
        .firstOrNull;
    if (mono == null) {
      markTestSkipped('no mono input here');
      return;
    }
    final wav = '${_dir.path}/mono_input.wav';
    expect(
      () => soloud.startCaptureV2(wav, device: mono),
      throwsA(isA<SoLoudAudioFormatNotSupportedCppException>()),
    );
    expect(soloud.isCaptureRecording, isFalse);
    expect(File(wav).existsSync(), isFalse);
  });

  test('an earlier take is safe under every name', () async {
    final soloud = SoLoud.instance;
    final take = File('${_dir.path}/earlier.wav');
    soloud.startCaptureV2(take.path, channels: Channels.mono);
    await _waitForInput(4800);
    soloud.stopCapture();
    final original = take.readAsBytesSync();

    final link = '${_dir.path}/earlier_link.wav';
    Link(link).createSync(take.path);
    final aliases = [take.path, '${_dir.path}/./earlier.wav', link];
    if (!Platform.isWindows) {
      final hard = '${_dir.path}/earlier_hard.wav';
      expect(Process.runSync('ln', [take.path, hard]).exitCode, 0);
      aliases.add(hard);
    }
    final upper = '${_dir.path}/EARLIER.WAV';
    if (File(upper).existsSync()) aliases.add(upper);

    final wav = '${_dir.path}/later.wav';
    final mirror = '${_dir.path}/later.mirror';
    for (final format in [
      SoLoudCaptureMirrorFormat.flac,
      SoLoudCaptureMirrorFormat.opus,
    ]) {
      for (final alias in aliases) {
        for (final (wavPath, mirrorPath) in [
          (alias, mirror),
          (wav, alias),
          // The mirror leading to this take's own WAV.
          (wav, '${_dir.path}/./later.wav'),
        ]) {
          expect(
            () => soloud.startCaptureV2(
              wavPath,
              channels: Channels.mono,
              mirrorPath: mirrorPath,
              mirrorFormat: format,
            ),
            throwsA(isA<SoLoudInvalidParameterException>()),
          );
          expect(soloud.isCaptureRecording, isFalse);
          expect(take.readAsBytesSync(), original);
          expect(File(wav).existsSync(), isFalse);
          expect(File(mirror).existsSync(), isFalse);
        }
      }
    }
  });

  test('the first exports keep the take when the mirror is the take', () async {
    final soloud = SoLoud.instance;
    final wav = '${_dir.path}/v1.wav';
    final start = soloud.startCapture(
      wav,
      channels: Channels.mono,
      mirrorPath: '${_dir.path}/./v1.wav',
      mirrorFormat: SoLoudCaptureMirrorFormat.flac,
    );
    expect(start.mirrorActive, isFalse);
    await _waitForInput(4800);
    final stop = soloud.stopCapture();
    expect(stop.mirrorSucceeded, isFalse);
    expect(stop.writerFailed, isFalse);
    expect(File(wav).lengthSync(), greaterThan(stop.frameCount * 4));
  });

  test('records along with playback from the given position', () async {
    final soloud = SoLoud.instance;
    final sound = await loadTestSound(duration: const Duration(seconds: 5));
    final wav = '${_dir.path}/along.wav';
    final mirror = '${_dir.path}/along.opus';
    final start = soloud.startCaptureAndPlayV2(
      wav,
      sound,
      channels: Channels.mono,
      volume: 0.05,
      startAt: const Duration(seconds: 1),
      mirrorPath: mirror,
      mirrorFormat: SoLoudCaptureMirrorFormat.opus,
    );
    final handle = SoundHandle(start.handle);
    expect(start.mirrorActive, isTrue);
    expect(soloud.getIsValidVoiceHandle(handle), isTrue);
    expect(soloud.getPause(handle), isFalse);
    await _waitForInput(24000);
    expect(
      soloud.getPosition(handle),
      greaterThan(const Duration(seconds: 1)),
    );
    await soloud.stop(handle);
    final stop = soloud.stopCapture();
    expect(stop.writerFailed, isFalse);
    expect(stop.mirrorSucceeded, isTrue);
    expect(studioCountOpusFrames(mirror).playableFrames, stop.frameCount);
  });

  test('numbers that are not finite start neither', () async {
    final soloud = SoLoud.instance;
    final sound = await loadTestSound();
    final wav = '${_dir.path}/not_finite.wav';
    for (final bad in [double.nan, double.infinity, double.negativeInfinity]) {
      for (final start in [
        () => soloud.startCaptureAndPlayV2(
          wav,
          sound,
          channels: Channels.mono,
          volume: bad,
        ),
        () => soloud.startCaptureAndPlayV2(
          wav,
          sound,
          channels: Channels.mono,
          pan: bad,
        ),
        () => soloud.startCaptureAndPlayV2(
          wav,
          sound,
          channels: Channels.mono,
          inputGainDb: bad,
        ),
      ]) {
        expect(start, throwsA(anything));
        expect(soloud.isCaptureRecording, isFalse);
        expect(soloud.getActiveVoiceCount(), 0);
        expect(File(wav).existsSync(), isFalse);
      }
    }
  });
}
