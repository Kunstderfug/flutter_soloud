---
name: flutter-soloud-loading
version: 14
description: Teaches how to load audio into flutter_soloud via loadAsset/loadMem/loadFile/loadUrl and joinTwoSources, choose between LoadMode.memory and LoadMode.disk, and manage the AudioSource lifecycle (disposeSource, autoDispose, allInstancesFinished). Use when a user asks to load or play an audio file, asset, URL, or byte buffer, to preload game sound effects (gunshots, footsteps, UI clicks) or background music, to fix load errors, "no sound" bugs or sounds that start late because they are loaded when played, to handle web platform constraints, to measure the loudness of a sound that is already loaded, or to clean up/dispose loaded sounds.
---

Loading in flutter_soloud is a two-step model, unlike audioplayers/just_audio: you first *load* bytes into the SoLoud C++ engine and get an `AudioSource` handle, then `play()` it any number of times, and finally *dispose* it yourself. There is no `setUrl`/`AudioPlayer` object that owns a resource for you — the `AudioSource` is just a hash (`soundHash`) referencing native memory until you dispose it.

## Minimal example

```dart
import 'package:flutter_soloud/flutter_soloud.dart';

Future<void> main() async {
  await SoLoud.instance.init();

  final source = await SoLoud.instance.loadAsset(
    'assets/sound.mp3',
    autoDispose: true, // disposed automatically when playback finishes
  );

  final handle = SoLoud.instance.play(source);
  // One source, many concurrent instances:
  final handle2 = SoLoud.instance.play(source);

  // Without autoDispose, dispose manually when the sound is no longer needed
  // (this also stops its playing handles):
  // await SoLoud.instance.disposeSource(source);
}
```

## The API shape

All loaders are on `SoLoud.instance` and require `await SoLoud.instance.init()` first (otherwise every loader throws `SoLoudNotInitializedException`).

- `Future<AudioSource> loadAsset(String key, {LoadMode mode = LoadMode.memory, AssetBundle? assetBundle, bool autoDispose = false})` — `key` is an asset key like `'assets/sound.mp3'` (NOT a file path). On native, the asset is copied to a temp file and loaded from there. On Web it reads the bundle bytes and delegates to `loadMem`, so it works everywhere.
- `Future<AudioSource> loadMem(String path, Uint8List buffer, {LoadMode mode = LoadMode.memory, bool autoDispose = false})` — `buffer` is the bytes of a *supported audio file* (any format listed below), not raw PCM. `path` is only a reference name to distinguish this buffer (e.g. `'my_sound.mp3'`), not a real filesystem path. The only loader usable on Web (and the one `loadAsset`/`loadUrl` delegate to there). On Web `memory` feeds the data to the engine in chunks, yielding to the event loop to keep the UI responsive. On every platform `disk` keeps a copy of the compressed bytes and decodes it while playing; it never reads a file (see `LoadMode` below). Bytes that cannot be decoded throw `SoLoudFileLoadFailedException` on every platform.
- `Future<AudioSource> loadFile(String path, {LoadMode mode = LoadMode.memory, bool autoDispose = false})` — absolute filesystem path. NOT available on Web: it throws `UnimplementedError` there (use `loadMem` instead).
- `Future<AudioSource> loadUrl(String url, {LoadMode mode = LoadMode.memory, http.Client? httpClient, bool autoDispose = false})` — downloads the file, then loads it (temp file on native, `loadMem` on Web). Non-`200` status throws `SoLoudNetworkStatusCodeException`. Pass your own `http.Client` when loading many URLs at startup — otherwise a new client is created per call. On Web the request is subject to normal CORS rules.
- `Future<AudioSource> joinTwoSources(String path, Uint8List bufferLeft, Uint8List bufferRight, {bool autoDispose = false})` — builds one stereo `AudioSource` from two buffers (bytes of supported audio files). Non-mono input is converted to mono on the native side; both sides are resampled to the engine sample rate; if lengths differ, the shorter side is padded with silence to match the longer. Always loads fully into RAM (`LoadMode.memory`), no `mode` parameter.
- `Future<AudioSource> playSource({String? asset, String? file, String? url, LoadMode mode = LoadMode.disk, ...})` — convenience that loads (with `autoDispose: true`) and then plays; exactly one of `asset`/`file`/`url`. The sound starts only after the load finishes, so do not use it for sounds that must start on an event.

### LoadMode

```dart
enum LoadMode {
  memory, // decode entire file into RAM: less CPU, low latency, fast seek
  disk,   // stream chunks from the file: less RAM, more CPU
}
```

Use `memory` (the default) for sound effects and short sounds. Use `disk` for long tracks such as background music or the songs of a music player: seeking is quick in every format that `disk` streams, MP3 included.

`disk` from a file on native platforms (`loadFile`, and `loadAsset`/`loadUrl` through their temporary file): each playing voice reads its file ahead on a thread of its own, so a slow read from storage, as on a phone while the app is in the background, does not stall the mix as long as the part to play has been read already. A part that has not, as right after a jump far into the file or when storage is slower than playback, is read on the audio thread, and slow storage can then stall the mix. Each playing voice holds about 8 s of its file (256 KB to 1 MB), and each source about 2 s of its start (64 to 512 KB), so a loop or a seek back to the start reads nothing from the file. WAV files may be larger than 4 GiB here, as RF64 too; RF64 files do not load with `memory`. `seek` passes the time to the engine as a 32-bit float of seconds, so a jump is not exact to the frame far into a long file: it can be about 0.12 ms off one hour in, and 0.5 ms four hours in. `seekPrecise` keeps double precision. For integer disk positions use `seekFrame`.

For file processing without an engine, create a `StudioMediaDecoder.createToken()` on the UI isolate. Send its integer to one worker for `openToken` and `read` (MP3 on native platforms, M4A on Apple). Use `strictImportValidation: true` for import and inspect `skippedMp3Frames` even on the final empty batch. Use `buildSeekTable: true` for random access. A sequential MP3 may report zero total frames until you count the decoded samples. Limit each read to `65536 ~/ info.channels` frames. Call `cancel` to interrupt a job and `close` in a finally block.

`disk` and the OS-decoded formats: M4A/MP4 files stream from disk on Android, iOS and macOS (sample-accurate seek, gapless loops). If streaming fails, the load fails without decoding the whole file. Raw AAC, AC-3 and E-AC-3 files, and M4A/MP4 on Windows and Linux, cannot be streamed from disk: they are fully decoded into memory when loaded, exactly like `memory`.

`disk` on Web: there is no disk, so the compressed bytes stay in memory and each voice decodes them while it plays. The load is quick and the memory is that of the file, not of the decoded samples (1 MB instead of about 30 MB for a 90 s stereo Ogg). The decoding runs in the audio callback, which is the main thread unless the page is cross-origin isolated, so keep it for music and long ambience. M4A/MP4 and AAC are decoded by the browser when loaded, exactly like `memory`.

Supported formats:
- **Core formats**: MP3, WAV, OGG (Vorbis/Opus/FLAC), FLAC.
- **OS-native formats** (via platform decoders on macOS, iOS, Android, Windows, Web, Linux): M4A, MP4 (audio tracks), AAC, AC-3 (Dolby Digital), and E-AC-3 (Dolby Digital Plus). *Linux note:* On Linux, decoding these formats requires FFmpeg shared libraries (`libavcodec` and `libavformat`) installed on the host system (e.g. `sudo apt install ffmpeg libavcodec-extra`, `sudo pacman -S ffmpeg`, or `sudo dnf install ffmpeg-free`). FFmpeg 4.4 to 8 is supported; without it, loading these formats throws `SoLoudAudioFormatNotSupportedCppException`. Core formats work out of the box without FFmpeg. For an MP4 file with a video track, the first audio track is played.

> [!NOTE]
> MP4 and M4A containers are supported for file, asset, URL, and memory loading, but are **NOT supported for chunk streaming** (`setBufferStream`/`setPullBufferStream`). For real-time streaming, use elementary streams such as AAC ADTS, AC-3, E-AC-3, OGG, MP3, WAV, or raw PCM.

### AudioSource lifecycle

`AudioSource` cannot be constructed directly; loaders return it.

- `await SoLoud.instance.disposeSource(source)` — stops all handles of the source and reclaims memory. Never `play()` a disposed source.
- `await SoLoud.instance.disposeAllSources()` — disposes everything loaded (not needed at engine shutdown).
- Both cut the voices that are playing, which can click. `fadeOut` (off by default, 10 to 20 ms are enough) fades them to silence first, and the future completes after the dispose: `await SoLoud.instance.disposeSource(source, fadeOut: const Duration(milliseconds: 20))`. During the fade the source is still loaded but `play()` already throws as for a disposed one (with `disposeAllSources`, every source).
- `SoLoud.instance.isValidAudioSource(source)` — true while the source is loaded.
- `source.autoDispose` (settable property or loader parameter) — when true, the source is disposed automatically once all its handles finish. Ideal for one-shot SFX; don't use for sources you replay.
- `source.soundPath` — the parameter (file path, asset key, URL, or buffer identifier) used to load this audio source (`''` for waveforms/speech).
- `source.tempFilePath` — the path to the temporary file created on disk when loading an asset or URL on native platforms (`''` if none was created).
- `source.handles` — unmodifiable set of `SoundHandle`s of currently playing instances.
- `source.soundEvents` — broadcast stream of `({SoundEventType event, AudioSource sound, SoundHandle handle, Duration position})` records. `SoundEventType` has only `handleIsNoMoreValid` (a handle finished or was stopped; `position` is where, since 5.5.3) and `soundDisposed` (no valid `handle`, `position` zero).
- `source.allInstancesFinished` — stream that fires each time the count of playing instances drops to zero; the safe-dispose signal:

```dart
source.allInstancesFinished.first.then((_) {
  SoLoud.instance.disposeSource(source);
});
SoLoud.instance.play(source);
```

### Parallel loading

Wrap loaders in `Future.wait` (or `.wait`) — measurably faster than sequential `await`s (20–40% per the docs):

```dart
final [click, music] = await [
  SoLoud.instance.loadAsset('assets/click.wav'),
  SoLoud.instance.loadAsset('assets/music.ogg', mode: LoadMode.disk),
].wait;
```

### Errors

All loaders throw `SoLoudException` subclasses (sealed base class). Catch the specific ones:

```dart
try {
  final source = await SoLoud.instance.loadUrl(url);
} on SoLoudNotInitializedException {
  // call SoLoud.instance.init() first
} on SoLoudNetworkStatusCodeException catch (e) {
  // loadUrl: non-200 HTTP status
} on SoLoudFileNotFoundException {
  // loadFile: no file at that path
} on SoLoudFileLoadFailedException {
  // unreadable, undecodable or unsupported data
} on SoLoudAudioFormatNotSupportedCppException {
  // no decoder on this platform: AAC/M4A/AC-3 on Linux without FFmpeg or
  // on a Windows N edition without the Media Feature Pack, AC-3/E-AC-3 on Web
} on SoLoudTemporaryFolderFailedException {
  // loadAsset/loadUrl: couldn't write the temp copy
}
```

`loadAsset` with a missing asset key throws the same `FlutterError` as `AssetBundle.load` — not a `SoLoudException`.

### Measuring a loaded sound's loudness

`Future<LoadedSourceLoudness> measureLoadedSourceLoudness(AudioSource source, {bool Function()? isCancelled, void Function(Duration)? onStepMeasured, Duration timeLimit = const Duration(seconds: 15)})` returns K-weighted (BS.1770) power per 100 ms bin, measured from the PCM the engine already holds. It does not decode the file again and does not copy PCM into Dart. It runs in native steps of at most `LoadedSourceLoudness.maxStepFrames` (65536) frames and gives the event loop a turn between them. Each step only *tries* the engine's locks, so it never blocks the mixer and is safe while the sound plays.

- **What it can measure:** a `LoadMode.memory` sound, or a finished `BufferingType.preserved` buffer stream fed float PCM or `BufferType.auto` bytes that are fully decoded. On Web every loaded file is such a stream: `loadMem`/`loadUrl` decode MP3, FLAC, Ogg, Opus and WAV in an auto stream, and the browser decodes M4A/AAC into a float stream. So a normal web load can be measured.
- **What it cannot:** `LoadMode.disk`, an unfinished or released stream, and, natively, an auto stream that is still decoding in the background after `setDataIsEnded`. These give `LoadedSourceLoudnessOutcome.unsupported`.
- **Outcomes, never thrown:** `measured` (bins in `powers`), `unsupported`, `busy` (the engine stayed locked through one step's retries; try later), `sourceChanged` (disposed, reloaded, reset or engine restarted mid-measurement), `cancelled` (`isCancelled` returned true between steps), `timedOut` (past `timeLimit`, for example in a throttled browser tab).
- **Is it still valid?** Before using the bins, call `loadedSourceLoudnessValidity(source, result)`. It is one cheap, non-blocking check, fine on every planning tick. `current` means use the bins. `busy` means skip them this time and ask again. `changed` means measure again. `unsupported` means don't retry until the sound changes. Keep a result per `AudioSource` and check it, because reuse alone does not prove the PCM is the same: a reset and refill of the same stream is a new version.
- **Fallback:** while a sound is not measured (unsupported, busy, timed out, or not yet reached), fall back to live analysis of the playing audio rather than waiting. Run one measurement at a time and measure only the sound needed next.

## Proactively recommend

When the user's request or existing code matches the left column, propose the
approach on the right in one or two sentences (what it is and what they gain),
then apply it if they agree or if they asked you to decide. Do not silently
rewrite working code, and do not propose it when the simpler call is enough.

| When you see | Recommend | Why |
|---|---|---|
| `loadAsset`/`loadFile`/`loadUrl` inside a tap, fire or collision callback, or a new `AudioSource` loaded for every shot | Load each sound once at startup or level load (in parallel with `.wait`), keep the `AudioSource`, and call `play()` on it every time | `play()` is synchronous and one source plays any number of overlapping voices; loading reads and decodes the file each time, and loading the same path again makes a second copy in memory (and logs a warning). Costs the memory of the preloaded sounds |
| `playSource(asset: ...)` for a gunshot, footstep, UI click or any sound that must start on the event | Preload with `loadAsset(..., mode: LoadMode.memory)` and `play()` | `playSource` loads first, so the sound starts after the load time; it is meant for one-off playback where that lag does not matter |
| Short sound effects loaded with `LoadMode.disk`, or long background music/ambience loaded with the default `LoadMode.memory` | `LoadMode.memory` for SFX, `LoadMode.disk` for long tracks | `memory` keeps decoded PCM in RAM: lowest CPU per voice and instant start, but minutes of music take a lot of RAM. `disk` keeps RAM low at the cost of decoding while playing. Same on web, where `disk` keeps the compressed bytes in memory |
| `Future.delayed(length)` followed by `disposeSource`, or one-off sounds that are never disposed | `autoDispose: true` on the loader, or `source.allInstancesFinished.first.then(...)` | The source is freed when its last voice really ends (also after a `stop()`), with no timer to keep in sync. Do not use it for sounds you replay |
| Many sequential `await loadAsset(...)` calls on a loading screen | `await [loadAsset(a), loadAsset(b), ...].wait` | The loads run in parallel; the plugin docs measure it 20 to 40% faster |
| Two files (intro + loop) stitched with a timer or a completion callback for looping music | One file and `play(source, looping: true, loopingStartAt: introLength)` (**flutter-soloud-playback**) | The engine jumps back to the loop point by itself, so there is no gap or overlap at the seam and only one file to load |
| Beeps, UI ticks, metronome clicks or placeholder SFX with no audio asset yet | `loadWaveform(WaveForm.square, false, 1, 0)` and `setWaveformFreq` (**flutter-soloud-synthesis**) | Generated by the engine: no asset, no decoding, nothing added to the app size |
| A very long or remote file (podcast, audiobook, DJ set) loaded whole with `loadUrl`/`loadMem` only to play and seek it | A pull-buffer stream (**flutter-soloud-pull-streaming**); for live radio a push stream (**flutter-soloud-streaming**) | `loadUrl` downloads the whole file before returning; a pull stream starts at once and keeps memory bounded. More code, one voice per stream, no MP4/M4A |

## Traps

- **Loading is not playing.** Coming from audioplayers, `loadAsset` does not emit sound. You must still call `SoLoud.instance.play(source)`.
- **`loadMem` takes encoded file bytes, not PCM.** Passing raw PCM samples yields a load failure. (For PCM there are separate buffer-stream APIs — outside this skill's scope.)
- **`loadFile` throws `UnimplementedError` on Web.** On Web always go through `loadMem` (get bytes from `rootBundle`, `http`, or a file picker).
- **Web CORS applies to `loadUrl`.** A URL that plays fine on mobile can fail in the browser if the server doesn't send CORS headers; this surfaces as a fetch error, not a SoLoud error code.
- **AC-3 / E-AC-3 on Web:** AC-3 and E-AC-3 audio formats are **not supported on the Web platform in any browser**. Chrome and Firefox lack Dolby licensing, and Safari's WebCodecs engine rejects raw AC-3 frames with Cocoa decoding errors, while Web Audio API does not decode raw `.ac3` files. Attempting to load AC-3 or E-AC-3 on Web throws `SoLoudAudioFormatNotSupportedCppException`. For web audio, use MP3, WAV, OGG/Opus, FLAC, or AAC.
- **Temp-file eviction on mobile.** `loadAsset`/`loadUrl` copy to the OS temp directory (`SoLoudLoader-Temp-Files`). The OS may purge it between load and play. A `LoadMode.disk` sound streams from that file, so `play()` then throws `SoLoudFileNotFoundException`. If the gap between load and play can be long, prefer `LoadMode.memory` (the audio is already decoded in RAM) or `loadMem`.
- **Playing a disposed source fails.** After `disposeSource`, do not `play()` that `AudioSource` again — check with `isValidAudioSource` if unsure. Same after `autoDispose` has fired.
- **`autoDispose` + looping never fires.** A looping handle never finishes, so the source is never auto-disposed until every handle is stopped.
- **Loading the same path again loads a second copy.** The call logs a warning and returns a new, independent `AudioSource` with its own decoded data: twice the memory, and disposing one does not stop or free the other. Load once, reuse.
- **`disposeSource` closes the event streams.** After disposal, `source.soundEvents`/`allInstancesFinished` are closed — don't add listeners to a disposed source.

## More depth

- Demos/tests in the repo: `example/tests/tests/load_mem.dart`, `example/tests/tests/join_two_sources.dart`, `example/tests/tests/auto_dispose.dart`, `example/tests/tests/all_instances_finished.dart`, `example/tests/tests/async_multi_load.dart`. Loaded-sound loudness: `test/fork/loaded_source_loudness_engine_test.dart` and, in the browser, `test/common/loaded_source_loudness_web_test.dart`. The main example app loads assets in `example/lib/main.dart`.
- Loader internals (temp files, cleanup): `lib/src/utils/loader_io.dart` and `lib/src/utils/loader_web.dart`.
- Exception hierarchy: `lib/src/exceptions/exceptions.dart` and siblings.

## Keeping this skill current

This skill ships inside the flutter_soloud package, so upgrading flutter_soloud can carry a newer revision of it than the copy installed in the project. To check, run:

```sh
dart run flutter_soloud:skills --check
```

It reports the installed and bundled skill versions and exits non-zero when an update is available. Offer to update with `dart run flutter_soloud:skills` (which touches only the skills, never pubspec or build files).
