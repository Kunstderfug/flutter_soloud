@Tags(['device'])
@TestOn('vm')
library;

import 'dart:io';

import 'package:flutter_soloud/flutter_soloud.dart';
import 'package:flutter_test/flutter_test.dart';

import '../support/sounds.dart';

void main() {
  setUpEngineTests();
  final engine = SoLoud.instance;

  tearDown(() {
    if (engine.isInitialized && engine.isCaptureRecording) {
      engine.cancelCapture();
    }
  });

  test('V3 validates before opening a device or creating a file', () async {
    final dir = Directory.systemTemp.createTempSync('capture_v3');
    addTearDown(() => dir.deleteSync(recursive: true));
    final path = '${dir.path}/invalid.wav';
    final sound = await loadTestSound();
    for (final frames in [65537, 0xffffffff, 0x100000001]) {
      for (final start in [
        () => engine.startCaptureListenV3(bufferSizeFrames: frames),
        () => engine.startCaptureV3(path, bufferSizeFrames: frames),
        () =>
            engine.startCaptureAndPlayV3(path, sound, bufferSizeFrames: frames),
      ]) {
        expect(start, throwsA(isA<SoLoudInvalidParameterException>()));
      }
    }
    for (final offset in [-2, 1, 61, 63, 64, 0x100000000]) {
      for (final start in [
        () => engine.startCaptureListenV3(inputChannelOffset: offset),
        () => engine.startCaptureV3(path, inputChannelOffset: offset),
        () => engine.startCaptureAndPlayV3(
          path,
          sound,
          inputChannelOffset: offset,
        ),
      ]) {
        expect(start, throwsA(isA<SoLoudInvalidParameterException>()));
      }
    }
    const missing = 'missing-device-for-capture-test';
    for (final start in [
      () => engine.startCaptureListenV3(expectedDeviceUid: missing),
      () => engine.startCaptureV3(path, expectedDeviceUid: missing),
      () =>
          engine.startCaptureAndPlayV3(path, sound, expectedDeviceUid: missing),
    ]) {
      expect(start, throwsA(isA<SoLoudCaptureDeviceNotFoundException>()));
    }
    expect(engine.isCaptureRecording, isFalse);
    expect(dir.listSync(), isEmpty);
  });

  test('listen then record the same named hardware input', () async {
    final devices = engine.listCaptureDevicesV3();
    for (final input in devices) {
      expect(input.deviceUid, isNotEmpty);
      expect(input.nativeChannels, inInclusiveRange(0, studioMaxInputChannels));
    }
    for (final input in engine.listCaptureDevicesV2()) {
      expect(input.deviceUid, isEmpty);
      expect(input.nativeChannels, inInclusiveRange(0, 2));
    }
    if (devices.isEmpty) {
      markTestSkipped('No input device');
      return;
    }
    final device =
        devices.where((d) => d.isDefault).firstOrNull ?? devices.first;
    final dir = Directory.systemTemp.createTempSync('capture_v3');
    addTearDown(() => dir.deleteSync(recursive: true));
    final listen = engine.startCaptureListenV3(
      device: device,
      channels: Channels.mono,
      inputChannelOffset: 0,
    );
    expect(listen.path, isEmpty);
    expect(engine.captureHealth().writtenFrames, 0);
    expect(engine.pauseCapture, throwsA(isA<SoLoudCaptureControlException>()));
    expect(engine.resumeCapture, throwsA(isA<SoLoudCaptureControlException>()));
    final stopped = engine.stopCapture();
    expect(stopped.path, isEmpty);
    expect(stopped.mirrorSucceeded, isFalse);
    expect(dir.listSync(), isEmpty);
    final path = '${dir.path}/record.wav';
    final sound = await loadTestSound();
    final start = engine.startCaptureAndPlayV3(
      path,
      sound,
      device: device,
      channels: Channels.mono,
      inputChannelOffset: 0,
      volume: 0,
    );
    expect(start.channels, 1);
    expect(engine.stopCapture().path, path);
    expect(File(path).existsSync(), isTrue);
    expect(
      () =>
          engine.startCaptureV3(path, device: device, channels: Channels.mono),
      throwsA(isA<SoLoudInvalidParameterException>()),
    );
  });
}
