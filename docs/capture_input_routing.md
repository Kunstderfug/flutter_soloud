# Native hardware input routing

1 January 2027

Call `listCaptureDevicesV3()` to get the input name, current list ID, opaque
`deviceUid`, and `nativeChannels`. A width of zero means unknown. V3 reports
up to `studioMaxInputChannels` (64). V2 still reports at most two and leaves
the UID empty. Both listings work before engine initialization.

Pass the chosen device to a V3 start. The engine checks its UID against a
fresh list and follows the device if its index changed. An explicit
`expectedDeviceUid` takes precedence and also works without an index.
If the UID is absent during enumeration or the device disappears while
opening, the start throws `SoLoudCaptureDeviceNotFoundException`.
Refresh the list and let the user select again. Identical names
or channel counts do not identify a device. CoreAudio supplies the UID
string. Elsewhere the UID encodes the backend device ID as lowercase hex.
Do not assume it persists across backend changes. On Windows and Linux,
a UID-bound start opens only the backend used for the fresh enumeration.
If that open fails, capture cannot switch to another backend or silently
record from miniaudio's null device.

Capture periods must be between 1 and 65,536 frames. Native capture checks
this before opening the device so that even the widest input fits the
backend’s 32-bit buffer size. V3 checks the same range before Dart passes
the frame count to native code.

## Select inputs

| Output | Zero-based inputChannelOffset | Hardware channels |
| --- | --- | --- |
| Mono | 0 through 63 | 1 through 64 |
| Stereo | 0, 2, …, 62 | 1–2, 3–4, …, 63–64 |
| Mono or stereo | -1 (default) | Legacy conversion and mixing |

Explicit routing requests the native input width. The callback selects
only the requested samples, then feeds the same gained signal to the
meter, monitor and recorder. A route that exceeds the available input
width fails with an unsupported format before any file is created.
An odd stereo offset is an invalid parameter. The callback rate must
match the requested rate. The device may convert its hardware rate.

## Listen and record

This example assumes an initialized engine, an input with at least four
channels, and a new WAV path.

```dart
void listen(SoLoud engine, CaptureDevice input) {
  engine.startCaptureListenV3(
    device: input,
    channels: Channels.stereo,
    inputChannelOffset: 2,
  );
}

void record(SoLoud engine, CaptureDevice input, String path) {
  engine.stopCapture();
  engine.startCaptureV3(
    path,
    device: input,
    channels: Channels.stereo,
    inputChannelOffset: 2,
  );
}
```

While listening, poll `captureLevelSnapshot()` and `captureClockSnapshot()`.
The input occupies the capture session, so `isCaptureRecording` is true.
The start and stop paths are empty. Stop reports the input frame count.
Writer and mirror health counters stay zero. Pause and resume report
`notRecording`. Stop or cancel before starting another session.

Monitoring remains off until the app checks the output route and enables
it with the current generation. Use headphones to avoid feedback. Ending
a session revokes permission, so check the route again for the new session.

`startCaptureAndPlayV3` starts a voice alongside the recording. Both recording
methods use V2 WAV and mirror formats, require new files, and support pause
and resume. Input capture is unavailable on the web.

## Simultaneous capture (V4)

Pass 1–16 `SoLoudCaptureLane` entries to `startCaptureMultiV4` or
`startCaptureListenMultiV4`. All lanes share one device, sample rate and
period. Omit both the device ID and UID to let the backend choose its
default input, even when no device is marked as default. An explicit UID
must match an available input.

Dart accepts rates and periods from 1 to 65,536. Use explicit
zero-based mono offsets or even stereo offsets. Overlapping inputs are
allowed. Each lane applies its own gain before metering, writing and
monitoring. Listening ignores paths and creates no files.

Recording needs distinct new WAV and mirror destinations. All lanes use the
same file formats. A storage failure starting a mirror leaves that lane's WAV
running. Check each start result's `mirrorActive`. The writers share a 64 MiB
ring budget. Each replaces its own overflow with silence in time order.

Read `getCaptureLevelSnapshotsMultiV4` and `getCaptureHealthMultiV4` in
request order. `pauseCaptureMultiV4` requests every flush before waiting up
to two seconds in total. Check each result's `flushed`. Use `resumeCapture`,
`cancelCapture`, latency, clock and monitor controls as for one lane.
`stopCaptureMultiV4().frameCount` counts accepted input frames. Each lane
reports frames actually written, or accepted frames when listening. Inspect
each writer's failure flag even when stop succeeds.

With multiple lanes, single-lane stop, level and health calls return
`invalidParameter`. Single-lane pause returns `captureControlInvalidParameter`
(8), surfaced as `SoLoudCaptureControlException`. These calls leave capture
running. Monitoring scales the sum by the inverse square root of the lane
count and softly limits the final mix above 0.85. This never changes the WAVs.
Web bindings report unsupported capture.
