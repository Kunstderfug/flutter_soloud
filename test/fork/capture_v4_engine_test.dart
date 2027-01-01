@Tags(['device'])
@TestOn('vm')
library;

import 'dart:io';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_soloud/src/bindings/bindings_player_ffi.dart';
import 'package:flutter_soloud/src/bindings/flutter_soloud_ffigen.dart'
    as native;
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

void main() {
  setUpEngineTests();
  final engine = SoLoud.instance;

  test('V4 rejects invalid input before narrowing to C widths', () {
    const lane = SoLoudCaptureLane(inputChannelOffset: 0, path: 'a.wav');
    final invalid = throwsA(isA<SoLoudInvalidParameterException>());
    for (final input in [
      <SoLoudCaptureLane>[],
      List.filled(17, lane),
      for (final offset in [-1, 64, 0x100000000])
        [SoLoudCaptureLane(inputChannelOffset: offset)],
      for (final offset in [1, 63])
        [SoLoudCaptureLane(inputChannelOffset: offset, channels: 2)],
      for (final channels in [0, 3, 0x100000001])
        [SoLoudCaptureLane(inputChannelOffset: 0, channels: channels)],
      for (final db in [double.nan, double.infinity, 800.0, 10000.0])
        [SoLoudCaptureLane(inputChannelOffset: 0, inputGainDb: db)],
      const [SoLoudCaptureLane(inputChannelOffset: 0, path: 'a\x00b')],
      const [SoLoudCaptureLane(inputChannelOffset: 0, mirrorPath: 'a\x00b')],
    ]) {
      expect(() => engine.startCaptureListenMultiV4(input), invalid);
    }
    for (final n in [-1, 0, 0x100000000]) {
      expect(() => engine.startCaptureMultiV4([lane], sampleRate: n), invalid);
    }
    for (final n in [-1, 0, 65537, 0x100000001]) {
      expect(
        () => engine.startCaptureMultiV4([lane], bufferSizeFrames: n),
        invalid,
      );
      expect(
        () => engine.startCaptureMultiV4([lane], wavBitsPerSample: n),
        invalid,
      );
    }
    for (final n in [-1, 0x100000000]) {
      expect(
        () => engine.startCaptureMultiV4([lane], mirrorBitrate: n),
        invalid,
      );
      expect(
        () => engine.startCaptureMultiV4([lane], mirrorBitsPerSample: n),
        invalid,
      );
    }
    for (final n in [-0x80000001, 0x80000000]) {
      expect(
        () => engine.startCaptureMultiV4([
          lane,
        ], device: CaptureDevice(n, false, 'x')),
        invalid,
      );
    }
    expect(
      () => engine.startCaptureMultiV4([lane], expectedDeviceUid: 'a\x00b'),
      invalid,
    );
    expect(engine.isCaptureRecording, isFalse);
    expect(
      native.CaptureControlResult.fromValue(8),
      native.CaptureControlResult.captureControlInvalidParameter,
    );
  });

  test('V4 paths follow the take across legacy, cancel and deinit', () async {
    final devices = engine.listCaptureDevicesV3();
    if (devices.isEmpty) {
      markTestSkipped('No input device');
      return;
    }
    final device =
        devices.where((d) => d.isDefault).firstOrNull ?? devices.first;
    final dir = Directory.systemTemp.createTempSync('capture_v4');
    addTearDown(() => dir.deleteSync(recursive: true));
    List<SoLoudCaptureLane> lanes(String key) => [
      for (var i = 0; i < 2; ++i)
        SoLoudCaptureLane(
          inputChannelOffset: 0,
          path: '${dir.path}/$key$i.wav',
          mirrorPath: '${dir.path}/$key$i.wv',
        ),
    ];
    void record(String key) => engine.startCaptureMultiV4(
      lanes(key),
      device: device,
      mirrorFormat: SoLoudCaptureMirrorFormat.wavPack,
    );
    record('take');
    expect(
      engine.pauseCapture,
      throwsA(
        isA<SoLoudCaptureControlException>().having(
          (e) => e.result,
          'result',
          CaptureControlResult.invalidParameter,
        ),
      ),
    );
    expect(engine.getCaptureLevelSnapshotsMultiV4(), hasLength(2));
    expect(engine.pauseCaptureMultiV4().every((p) => p.flushed), isTrue);
    expect(engine.getCaptureHealthMultiV4(), hasLength(2));
    engine.resumeCapture();
    final stopped = engine.stopCaptureMultiV4();
    for (var i = 0; i < 2; ++i) {
      expect(stopped.lanes[i].path, lanes('take')[i].path);
      expect(stopped.lanes[i].mirrorPath, lanes('take')[i].mirrorPath);
      expect(stopped.lanes[i].frameCount, stopped.frameCount);
    }
    record('cancel');
    engine.cancelCapture();
    final legacy = '${dir.path}/legacy.wav';
    engine.startCaptureV3(legacy, channels: Channels.mono, device: device);
    expect(engine.stopCaptureMultiV4().lanes.single.path, legacy);
    record('shutdown');
    engine.deinit();
    await initTestEngine();
    // Bypass SoLoud start so only predeinit could have cleared the paths.
    FlutterSoLoudFfi().startCaptureMultiV4(
      lanes('raw'),
      48000,
      256,
      device.id,
      device.deviceUid,
      32,
      SoLoudCaptureMirrorFormat.none,
      0,
      0,
      listenOnly: true,
    );
    for (final result in engine.stopCaptureMultiV4().lanes) {
      expect(result.path, isEmpty);
      expect(result.mirrorPath, isNull);
    }
    engine.startCaptureListenMultiV4(lanes('listen'), device: device);
    for (final result in engine.stopCaptureMultiV4().lanes) {
      expect(result.path, isEmpty);
      expect(result.mirrorPath, isNull);
    }
    engine.startCaptureMultiV4([lanes('single').first], device: device);
    expect(engine.stopCapture().path, lanes('single').first.path);
  });

  test('V4 records two lanes at 96 kHz with WAV and FLAC mirrors', () {
    final devices = engine.listCaptureDevicesV3();
    if (devices.isEmpty) {
      markTestSkipped('No input device');
      return;
    }
    final device =
        devices.where((d) => d.isDefault).firstOrNull ?? devices.first;
    final dir = Directory.systemTemp.createTempSync('capture_v4_96k');
    addTearDown(() => dir.deleteSync(recursive: true));
    final lanes = [
      for (var i = 0; i < 2; ++i)
        SoLoudCaptureLane(
          inputChannelOffset: 0,
          path: '${dir.path}/take_$i.wav',
          mirrorPath: '${dir.path}/take_$i.flac',
        ),
    ];
    final started = engine.startCaptureMultiV4(
      lanes,
      device: device,
      sampleRate: 96000,
      wavBitsPerSample: 24,
      mirrorFormat: SoLoudCaptureMirrorFormat.flac,
    );
    expect(started, hasLength(2));
    for (final lane in started) {
      expect(lane.sampleRate, 96000);
      expect(lane.channels, 1);
      expect(lane.mirrorActive, isTrue);
    }
    final stopped = engine.stopCaptureMultiV4();
    expect(stopped.lanes, hasLength(2));
    for (var i = 0; i < 2; ++i) {
      expect(stopped.lanes[i].sampleRate, 96000);
      expect(stopped.lanes[i].path, lanes[i].path);
      expect(stopped.lanes[i].mirrorPath, lanes[i].mirrorPath);
      expect(stopped.lanes[i].writerFailed, isFalse);
      expect(stopped.lanes[i].mirrorSucceeded, isTrue);
    }
  });
}
