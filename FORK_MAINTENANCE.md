# Fork maintenance

This repository is a fork of
[alnitak/flutter_soloud](https://github.com/alnitak/flutter_soloud)
(the `upstream` remote). GPhil uses it through a path dependency
(`/Volumes/DEV/gphil-flutter/pubspec.yaml`: `path: ../flutter_soloud`). This
page explains what the fork adds, where it touches upstream files, and how to
merge a new upstream release.

The aim: fork code lives in files that upstream does not have, so a merge only
conflicts on a few short, marked lines. When a fork assumption breaks, a test
fails with a message that names the cause.

## What the fork adds

| Area | Files the fork owns | Hooks in upstream files |
|---|---|---|
| Public Dart API (capture and its V2 and V3 calls, idle stop, voice-group start and handoff, engine session, playback anchors, loop gap, loaded-source loudness) | `lib/src/fork/soloud_fork_api.dart` (a part of `soloud.dart`: the private mixin `_SoLoudForkApi`) | `lib/src/soloud.dart`: the `part` line, two lifecycle calls, and one `// fork: begin` ... `// fork: end` block of public forwarders. The forwarders keep the dartdoc pages and let mocktail mocks see the members. |
| Dart bindings | `lib/src/fork/bindings_player_fork.dart`, `bindings_ffi_fork.dart`, `bindings_player_web_fork.dart` (mixins, parts of the binding files) | `bindings_player.dart`, `bindings_player_ffi.dart`, `bindings_player_web.dart`: `part` lines and `with` clauses. `js_extension.dart`: the web bindings of `scheduleVoiceGroupStartAt`, `handoffVoiceGroups`, `setVoiceEnvelope`, `clearVoiceEnvelope`, `getLoadedSourcePcmInfo` and `measureLoadedSourceLoudness`, and `setValue` for doubles. |
| Fork enums and types | `lib/src/fork/fork_enums.dart` (`VoiceGroupStartResult`, `ClapHostEventType`, `ClapNoteDialect`, `LoadedSourceLoudnessStatus`); `lib/src/fork/playback_anchor.dart` (`PlaybackAnchorState`, `PlaybackAnchor`, `PlaybackAnchors`, re-exported by `fork_enums.dart`) | `lib/src/enums.dart`: one export line; `LoadedSourceLoudnessStatus` in `src/enums.h` (marked `// fork:`). |
| Input capture | `lib/src/capture/`, `lib/src/helpers/capture_device.dart`, `src/capture/`, `src/wavpack/` (vendored WavPack encoder) | Exports in `lib/flutter_soloud.dart`; the native exports (see below). |
| CLAP plugin hosting (desktop) | `lib/src/clap/` (its own API, not part of the mixin), `src/clap/`, `src/clap_bindings.cpp`, `src/plugin_ui/`, `src/plugin_audio_barrier.h`; declarations in `src/fork/fork_bindings.h` | `src/bindings.h` includes `fork/fork_bindings.h`; `hook/build.dart` (`enable_clap`). |
| Detached plugin effects (12 Dec 2026) | `lib/src/fork/detached_effect.dart` (the `DetachedEffect` mixin), `vst3_detached.dart` and `vst3_detached_web.dart` (parts of the VST3 host files), `src/fork/vst3_reset.cpp` (`soloud_vst3Reset`, and the delivery of waiting knob changes before a state is saved; not compiled for the web). The CLAP side is in `lib/src/clap/` and `src/clap/`. | `lib/src/vst3/vst3_host_ffi.dart` and `_web.dart`: one import and one `part` line each; `lib/flutter_soloud.dart`: one export; `src/vst3/vst3_host.{h,cpp}`, `src/vst3/vst3_param_changes.h` and `soloud_vst3GetState` in `src/bindings.cpp`, marked `// fork:`. |
| Classical Leveler filter | `lib/src/filters/classical_leveler_filter.dart`, `src/filters/classical_leveler_*`, `src/filters/classical_k_weighting.h` | `FilterType.classicalLevelerFilter` in `lib/src/filters/filters.dart` and `ClassicalLevelerFilter` in `src/enums.h` (both after `customFilter`); `isValidFilterType` in `src/bindings.cpp`; `src/filters/filters.{h,cpp}`. |
| Loaded-source loudness (GPhil's Classical Leveler look-ahead on every platform) | `lib/src/fork/loaded_source_loudness.dart` (result type, the step loop and the validity check), `src/fork/loaded_source_loudness.{h,cpp}` (K-weighted 100 ms bins from a `Wav`'s planar `mData` or a finished preserved `BufferStream` holding float PCM, fed as floats or decoded from `BufferType.auto` bytes; one step of at most 65536 frames per call) | `ActiveSound::forkSerial` in `src/active_sound.h` and one line in `Player::addSound` (`src/player.cpp`), both marked `// fork:`; the file in `src/CMakeLists.txt`; one export in `lib/flutter_soloud.dart`. |
| Native fork exports | `src/fork/` (`fork_bindings.h` is an ffigen entry point in `ffigen.yaml`; `player_playback_anchor.cpp` holds `getPlaybackAnchors`, `seekPrecise` and `setLoopGap`; `player_voice_group.cpp` holds `scheduleVoiceGroupStartAt` and `handoffVoiceGroups`; `player_voice_envelope.cpp` holds `setVoiceEnvelope` and `clearVoiceEnvelope`) | `src/bindings.{h,cpp}`, `src/player.{h,cpp}`: marked `// fork:`. |
| Capture formats (27 Dec 2026) | `src/capture/`: `capture_format.h` (what `startCaptureV2` accepts, and creating its files without ever touching an existing one), `pcm24.h` (the one float to 24-bit rule), `capture_writer.cpp` (rounds once on the writer thread, hands its files to the system about once a second with `fflush`, never `fsync`, so only a crash of the app is covered, answers each pause request by its own number), `capture_mirror.cpp` (its health is one atomic, so `getCaptureHealth` can read it on any thread; `CaptureSession` numbers its takes in `mHealthGeneration`, odd while one runs, and gives numbers only if that did not change while it read them, and the export pins the player), `flac_file_encoder.*`, `opus_file_encoder.*`, `wav_file.*` (an 80-byte header whose `JUNK` chunk becomes `ds64` when a take outgrows RIFF; the order of the writes in `finalizeCaptureWav` matters, `CaptureWavReader` reads the file after each of them and after a part of one, but only in the exact 80-byte layout, and 44-byte headers of earlier versions too), `studio_file.*` (stdio with UTF-8 paths on Windows and separate disk-full errors; `StudioFilePin` holds a created file and its folder so that cleanup deletes only that file, and moves finished encoder output into place without replacing anything). `test/fork/run_capture_session_start_test.sh` fails every allocation of a start on the null backend; `test/fork/run_large_wav_test.sh` covers the headers and plays sparse files past 4 GiB | None beyond input capture. Never change the old exports `startCapture`, `startCaptureAndPlay` and `listCaptureDevices`: keep V2 widths capped at two. |
| Simultaneous capture (1 Jan 2027) | [V4 routing](docs/capture_input_routing.md). The six C exports in `src/fork/capture_multi_bindings.cpp` validate disjoint arrays before touching the session. Keep the fixed lane slots alive for concurrent health readers. The single producer and consumer of each writer ring publish overflow and drained silence separately. Preserve the ring recheck in `drainSilence`. | `captureControlInvalidParameter` (8), generated FFI and the web export check. Run the session, writer and monitor tests in `test/fork` in plain, ASan/UBSan and TSan modes. |
| [Hardware input routing](docs/capture_input_routing.md) (30 Dec 2026) | V3 listing carries device UIDs and widths up to 64. Keep the channel limit in `capture_models.h` and `capture_device.dart` aligned. `capture_session.cpp` opens routed inputs at native width, selects samples before metering and monitoring, and resets health before publishing any session, including fileless listening. `run_capture_session_start_test.sh` also runs `capture_channel_routing_test.cpp` against injected devices. | `captureDeviceNotFound` in the native and Dart error enums, descriptions and exception mapping. |
| Live monitoring (28 Dec 2026) | `src/capture/capture_monitor.h`: the permission (generation, what holds it back, epoch and on/off in one atomic word, which every buffered frame carries too, so audio from before a revocation cannot play, and ending a hold starts a new generation in the same step), the ring between the input and output callbacks, and the drift correction between the two devices. Process-wide and never freed, so a late callback is harmless. `revoke()` takes no lock: iOS calls it on the thread that posts a route change. `hold()`/`release()` refuse permission while a take is paused, the output is interrupted or a reroute is under way. `state()` also reports the macOS output's `AudioObjectID` (`Output::deviceId`, 0 elsewhere) with the generation it belongs to; it reads again if any of that word changed, so adopt only under a hold or an `OutputReplacement`. `forgetOutputDevice()` needs neither. `getCaptureMonitorState` then turns the id into 0 if CoreAudio says that device is not alive: macOS moves an output unit off a removed device by itself, and miniaudio keeps the old id. The exports are in `fork_bindings.*`, the call to `push()` in `capture_session.cpp`. Test: `test/fork/run_capture_monitor_test.sh` (also `--asan`, `--tsan`, `--fast-math`); on macOS `coreaudio_device_change_test.sh` and `coreaudio_reroute_failure_test.sh`; on Android `aaudio_reroute_race_test.sh` (`HWASAN=1` for HWASan) and `opensl_fallback_test.sh` | `soloud_miniaudio.cpp`, marked `flutter_soloud local patch (live monitoring)`: `mix_monitor()` at the very end of `soloud_miniaudio_audiomixer`, after every tap, into the device's own request buffer, or, where miniaudio resamples that, in the `OutputHook` of our resampler (`soloud_miniaudio_resampler.h`), so that its filter never holds input. For that, `use_engine_block()` turns off miniaudio's fixed-size callback (except on the web), whose buffer would hold already mixed input across a revocation, and `render_engine_block()` collects the engine's fixed blocks instead; start `gDevice` only through `start_output_device()`, which must not touch the device's converter, as CoreAudio and WASAPI reroutes rebuild that without our locks, and only asks the callback to drop the old block (`gEngineBlockStale`); `OutputReplacement` before the device lock in every function that opens, replaces, stops or closes `gDevice` (a new one needs it too); `revoke()` first in `on_notification` and the iOS route observer; `monitorOutputOf()`, which reads miniaudio's private device handles to notice a move that is reported late, so check it when miniaudio is updated. It goes by the back end in use, and one it does not know is refused; AAudio streams are told apart by a serial counted at the stream gate, and an AAudio error holds the permission until `outputRerouteDone()`, a job queued behind miniaudio's reroute, finds the new stream started (one such job at most, as miniaudio drops reroutes when its queue of 32 is full; `OutputRerouteRetry` posts it again until it fits). If no start succeeds (`gOutputStartOwed`), only `start_output_device()` or closing the device ends that; and `adoptOpenedOutput()` right after every `ma_device_init()` of `gDevice`, before it is started: it reads the device under the lock miniaudio reroutes it with (`outputRerouteMutex()`: `g_DeviceTrackingMutex_CoreAudio`, `wasapi.rerouteLock`), so check that too when miniaudio is updated; macOS also listens for a change of the device's data source. Closing `gDevice` calls `forgetClosedOutput()`. On macOS `audioOutputUnitStopHook()` replaces the context's `AudioOutputUnitStop`: a reroute starts by stopping the old output's unit, so the reported id goes then, and `gOutputUnitGone` keeps it from being adopted again until "rerouted" or a close, as miniaudio does not report a reroute that failed. Check that order too when miniaudio is updated. `soloud.dart`: the three public methods |
| Studio media (1 Jan 2027) | `src/fork/studio_media_decoder.cpp`, `studio_codec_types.h` and `lib/src/fork/studio_codec*.dart`. Keep file I/O off the registry lock. Cancel checks belong between MP3 frames on both passes. Run `test/fork/run_studio_media_decoder_test.sh` plain, with `--asan` and with `--tsan`. | `src/player.cpp` sniffs MP4 before WavStream. NativeStream and WavStream override `seekFrame`. Only scheduled voices skip late starts. Check `test/common/native_stream_test.sh` and `test/fork/run_disk_routing_test.sh`. |
| Studio codecs (27 Dec 2026) | `src/fork/studio_codecs.cpp`, `studio_codec_types.h`, `src/capture/opus_file_decoder.*`; `lib/src/fork/studio_codec*.dart` | One export line in `lib/flutter_soloud.dart`, source entries in `src/CMakeLists.txt` and `web/compile_wasm.sh`. No engine needed. Not on the web; builds with `NO_XIPH_LIBS` report unsupported. |
| Ogg Opus end trim (27 Dec 2026) | none | `src/soloud/src/audiosource/wav/mb_ogg.cpp`, marked as a flutter_soloud local patch; tests in `test/common/ogg_chain_test.cpp`. |
| Scheduled stops and fades (29 Dec 2026) | none | `soloud_core_faderops.cpp` and `soloud.h`, marked as flutter_soloud local patches. Keep the audio mutex from reading `mStreamTime` through setting every voice's countdown or fade, including a fade's optional stop. `test/fork/run_schedule_stop_atomicity_test.sh` (also `--asan`) mixes 256 frames at the first unlock. |
| Ogg Opus output gain and packets of up to 120 ms (28 Dec 2026) | none | `src/soloud/src/audiosource/wav/mb_ogg.cpp`, marked as flutter_soloud local patches. Playback must match `src/capture/opus_file_decoder.cpp`, which offline export reads with, so change both together. Test: `test/fork/run_opus_playback_match_test.sh` (also `--asan`). |
| File peaks (4 Dec 2026) | `src/fork/peak_job.cpp` (checked libFLAC jobs, shared token lifetime and atomic cancel), `peak_reducer.{h,cpp}` (format-independent PCM buckets); `lib/src/fork/flac_peaks*.dart` and `peak_types.dart` | Native-only declarations in `fork_bindings.h`, generated FFI, public export, two CMake source entries. The build hook and native test list already collect `src/fork/*.cpp`. No playback-engine lock or initialization. Builds with `NO_XIPH_LIBS` report unavailable (7); missing ABI symbols do too. Channel-layout fallback is 29; dimension/resource limits are 1 and must never retry in a legacy reader. |
| Other native changes | none | `src/filters/filters.cpp`, `src/vst3/vst3_host.cpp`, `src/vst3/vst3_editor_macos.mm`, `src/device_lifecycle_test_hooks.h`. |
| WAV files past 2 GiB (27 Dec 2026) | none | `soloud_file.{h,cpp}` (`length64`, `pos64`, `seek64` beside the 32-bit calls, which stop at their limits; `seek64` returns whether it moved, and the read-ahead reader and the voice read nothing after one that failed, and a WAV's decoder gets no part of a frame then) and `soloud_wavstream.{h,cpp}` (64-bit offsets, frames and read-ahead, `RF64`), marked as flutter_soloud local patches. Tested for WAV from disk only: FLAC shares the 64-bit calls but is untested at that size, Ogg and MP3 stay below 2 GiB, and `Wav` in memory does not take RF64. |
| Vendored SoLoud changes | `src/soloud/src/core/soloud_core_voicegroup_start.cpp` (voice-group start at one deadline); `soloud_core_voicegroup_handoff.cpp` (`Soloud::handoffVoiceGroups`); `soloud_core_playback_anchor.cpp` (`Soloud::getPlaybackAnchors`: where each voice's next source frame is heard) and `soloud_fork_playback.h` (the loop-frame, loop-gap, mixer-step and read-cursor helpers it shares with the mixer); `soloud_core_voice_envelope.cpp` (`Soloud::setVoiceEnvelope`) and `soloud_fork_voice_envelope.h` (its gain formula and the loop that applies it) | `src/soloud/`: marked `// ###### flutter_soloud local patch (...) ######` or `// fork:`. The playback anchors add one-line hooks in `soloud.cpp` (the mixer step and its `static_assert`), `soloud_core_basicops.cpp` (`seek` follows the real read cursor), `soloud_core_looping.cpp` (a loop wrap seeks to the exact loop frame, after the voice's loop gap), `soloud_core_voicegroup_start.cpp` (a bus member's delay is in its bus's time), and virtual `fork_getSourceCursor` / `fork_busPassInfo` in `soloud_audiosource.h`, `soloud_wav.h` and `soloud_bus.h`. The voice envelope adds three members to `AudioSourceInstance`, two blocks in `mixBus_internal` and its cursor to `VoiceCheckpoint`. |
| Web: Safari call guard (float arguments into wasm exports) | `web/flutter_soloud_call_guard.js` (a classic script shipped as-is), `web/init_soloud_fork.dart` (loads and applies it), `test/fork/web_call_guard/` | `web/init_soloud.dart`: one import and one call before `self.Module_soloud` is published, marked `// fork:`; the generated `web/init_soloud.js` (with `.map` and `.deps`); the asset line in `pubspec.yaml`. |
| Web: time stretch for GPhil tempo curves (21 Dec 2026) | `src/fork/fork_stretch_web.cpp` (Signalsmith Stretch, ABI v2, the whole file inside `#ifdef __EMSCRIPTEN__`), `lib/fork_stretch.dart` (its own library, not exported by `flutter_soloud.dart`), `lib/src/fork/fork_stretch_{web,js,stub}.dart`, `test/fork/web_stretch/`, `test/fork/run_web_stretch_test.sh` | `web/compile_wasm.sh` already compiles `../src/fork/*.cpp`; one `// fork:` line in `web/check_wasm_exports.cjs` and one in `test/common/web_bindings_sync_test.dart`, both reading `fork_stretch_js.dart` as bindings. |
| Web: stream callbacks released (21 Dec 2026) | the helpers at the end of `lib/src/fork/bindings_player_web_fork.dart` | `bindings_player_web.dart`: `disposeSound`, `disposeAllSound`, `deinit`, `deinitAsync` and `_addStream`, one `// fork:` line each. |
| Build | none | `hook/build.dart`, `src/CMakeLists.txt`, `web/compile_wasm.sh`, the test build helpers in `test/support/`. |
| Tests | `test/fork/` (Dart and native tests, `fork_registry.dart`, `fork_symbols.dart`, `all.sh`) | One spread line each in `test/common/api_before_init_test.dart`, `filters_api_test.dart` and `web_bindings_sync_test.dart`; the header list in `ffigen_bindings_sync_test.dart`; the leveler's index in `filter_type_test.dart`; one `#include` in `test/common/device_coordinator_test.cpp`. |
| Example app | `example/tests/idle_engine`, `example/tests/input_capture`, `example/integration_test/clap_wrapper_test.dart` | Microphone permissions in the example's platform files. |

### Finding every hook

```bash
git grep -nE "(//|#) fork:"                   # Dart, C++, shell and test hooks
git grep -n "flutter_soloud local patch" src/soloud   # vendored SoLoud changes
git diff --stat --diff-filter=M vX.Y.Z        # every upstream file the fork changes
```

A hook is one short line or a small marked block. When a merge conflicts on a
hook, keep upstream's change and put the hook line back.

## Automated upstream maintenance

Owner authorisation, 30 November 2026: the `soloud-upstream-maintenance` skill
may create integration commits and ordinary, never forced, pushes to
`feature_capture-v5.0` after its Sol 6.1 high / Opus 5.5 high review and validation
gates. Push the fork before the app; app changes are limited to a regenerated
`pubspec.lock` on `v2_daw`. Release branches and other feature branches are never
changed. The skill's restricted unattended sync preserves dirty or busy machines
and catches them up later.

Track tagged upstream releases by default. Untagged `main` requires an explicit
owner choice. Also check pub.dev for releases without tags: a new untagged
published version needs a verified commit pin or owner choice of main, and must
alert if unresolved rather than being silently ignored. A candidate must be unchanged across daily observations for at
least 23 hours (a tolerance around 24 hours for scheduler jitter), with configured
upstream CI green. Every integration commit message records its exact pinned
upstream SHA and whether it was tagged. An upstream history rewrite stops the
workflow and raises an alert. `/Volumes/DEV/soloud-maint/PAUSE` pauses it.

This is a scoped exception to manual commit/push guidance only while following
that skill. It does not authorise app-store submissions or production deploys.

## Merging an upstream release

Do the steps in order. Use a folder on `/Volumes/DEV` for temporary files
(`TMPDIR=/Volumes/DEV/agent-tmp/<task>`) on every build and test command.

1. **Turn on rerere once per clone**, so git remembers how you resolved a
   conflict and reuses it next time:

   ```bash
   git config rerere.enabled true
   git config rerere.autoupdate true
   ```

2. **Fetch and merge the release tag** (not `upstream/main`):

   The scoped automation exception is defined in **Automated upstream
   maintenance** above; follow its selected target policy instead when invoked.

   ```bash
   git fetch upstream --tags
   git merge vX.Y.Z
   ```

   Resolve the conflicts. Most should be on `// fork:` lines. Check the
   "Known weak spots" below for the places that break without a conflict.

3. **Regenerate the FFI bindings:**

   ```bash
   dart run ffigen --config ffigen.yaml
   ```

4. **Rebuild the WASM builds:**

   ```bash
   cd web && source /Volumes/DEV/emsdk/emsdk_env.sh && ./compile_wasm.sh
   ```

   Never point `EM_CACHE` at an empty folder: Emscripten then rebuilds all
   its system libraries, which is slow and can change the output. Leave it
   unset (the emsdk's own cache) or reuse a filled cache. Commit the four
   files in `web/` in their own commit, `update wasm libs`.

5. **Regenerate the native test CMake file:**

   ```bash
   python3 test/support/gen_cmake.py
   ```

6. **Dart checks:**

   ```bash
   flutter analyze          # no new issues
   flutter test             # includes test/fork and the contract tests
   ```

7. **Native tests:**

   ```bash
   ./test/macos/all.sh      # or test/linux/all.sh: upstream's native tests
   ./test/fork/all.sh       # the fork's native tests
   ```

   `test/common/vst3_param_changes_test.sh` prints `SKIPPED` without a VST3
   prebuild. Set `VST3_PREBUILD_DIR` to the
   `.dart_tool/flutter_soloud/vst3/prebuild` folder of a checkout that has
   built with VST3 enabled (for example `/Volumes/DEV/flutter_soloud`).

8. **GPhil checks**, at `/Volumes/DEV/gphil-flutter` (it builds against
   `/Volumes/DEV/flutter_soloud`, so run them once the merge is in that
   checkout):

   ```bash
   flutter analyze
   flutter test
   ```

   See "GPhil compatibility" below for what usually breaks.

## Known weak spots

These are the places where an upstream change breaks the fork without a merge
conflict. Each has a test that fails, named in brackets.

- **Filter enum order.** The fork's `ClassicalLevelerFilter` comes after
  `CustomFilter`, in `src/enums.h` and in `FilterType`. If upstream adds a
  filter, the fork's value must stay last in both lists, with the same index.
  Upstream's `isValidFilterType` (`src/bindings.cpp`) must accept the fork's
  value: in 5.4.0 its new upper bound rejected it.
  [`test/fork/filter_type_contract_test.dart` activates every `FilterType` on
  the real engine and checks the native parameter count, so an index that
  points at another filter fails too.]
- **Native test source list.** The native test builds take the plugin's
  sources from one list, `test/support/plugin_sources.txt` (read by
  `test/support/engine_sources.sh`, `test/support/plugin_build.sh`,
  `test/support/native_build.ps1` and `test/docker/windows_native.sh`). The
  fork's `src/fork/` and `src/capture/` are one marked block at its end, and
  the test builds get `-DNO_WAVPACK_LIBS` from one marked line in
  `plugin_sources()` (plus `Get-PluginDefines` in `native_build.ps1` and the
  plugin library line in `windows_native.sh`). A new upstream script that
  lists sources by hand instead of calling `plugin_sources` misses them.
  `hook/build.dart`, `src/CMakeLists.txt` and `web/compile_wasm.sh` still
  list the sources themselves. [`test/common/plugin_sources_test.dart` fails
  when the list misses a source the hook builds; a native test that misses
  the define fails to link]
- **Registry tests.** `test/common/api_before_init_test.dart`,
  `filters_api_test.dart` and `web_bindings_sync_test.dart` check that every
  member, filter or export is listed. The fork's entries are in
  `test/fork/fork_registry.dart` and `test/fork/fork_symbols.dart`. If
  upstream rewrites one of these tests, put the `// fork:` spread line back.
  `api_before_init_test` reads `soloud.dart` as text, including the mixins in
  its part files; if upstream changes how `class SoLoud` is declared, update
  its parser. [the registry test reports the unlisted member]
- **FFI and web symbols.** Every fork export must be generated by ffigen and
  either bound on the web (`js_extension.dart`) or excluded with a reason.
  CLAP is not compiled for the web. [`ffigen_bindings_sync_test` and the
  "fork FFI symbols on the web" group of `web_bindings_sync_test`]
- **Test layout moves.** Upstream moved its tests into `test/common/` in
  5.4.0. The fork's tests are in `test/fork/` and their runners find the repo
  root from their own path. `test/common/device_coordinator_test.cpp`
  includes `../fork/device_domain_idle_stop_test.inc`; keep that line.
- **Native return types.** Upstream may change what an export returns (for
  example `getFilterParams` returns a `PlayerErrors` code, not a bool). The
  fork's native tests must follow. [`test/fork/all.sh`]
- **Loaded-source PCM layout.** `measureLoadedSourceLoudness` reads SoLoud's
  `Wav::mData` (planar float, `mSampleCount` frames per channel) and a
  `BufferStream`'s `PCMBuffer` (interleaved float, `PRESERVED` buffering,
  ended, read offset 0). A stream counts when it was fed `PCM_F32LE`, or
  `AUTO` bytes whose decoder has nothing left (`hasPendingData()`), and,
  natively, only while `mBackgroundDecodeThread` is not joinable: that
  thread changes the decoder without a lock, so it is checked first. On the
  web `setDataIsEnded()` drains the decoder itself, and `loadMem`/`loadUrl`
  never make a `Wav`: MP3, FLAC, Ogg, Opus and WAV become `AUTO` streams and
  M4A/AAC browser-decoded float streams (`_loadMemWeb` in
  `lib/src/soloud.dart`). The measurement takes `sounds_mutex` and the
  buffer mutex with `try_lock` only, so it never blocks the mixer. If
  upstream changes either layout, how a buffer stream decodes, drains or
  releases played data, or the K-weighting in
  `classical_k_weighting.h`, the bins change: bump
  `LoadedSourceLoudness.derivationVersion` so cached envelopes are measured
  again. [`test/fork/run_loaded_source_loudness_test.sh` checks golden bins,
  the planar and interleaved paths, decoded `AUTO` streams against the same
  file loaded into a `Wav`, refusal while the decode thread exists, the
  locks and source changes between steps;
  `loaded_source_loudness_engine_test.dart` checks the same golden bins
  through Dart on the real engine;
  `test/common/loaded_source_loudness_web_test.dart` (browser, both WASM
  builds) checks real `loadMem`/`loadUrl` MP3 and FLAC against the native
  bins and that Ogg, Opus, WAV and M4A measure]
- **Vendored SoLoud.** The local patches in `src/soloud/` (render-ahead,
  device callbacks, mix checkpoints, voice groups, playback anchors) conflict
  whenever upstream updates SoLoud. Keep every marked patch.
- **Playback anchors follow the mixer.** `getPlaybackAnchors` predicts which
  source frame the next mix reads, so it repeats the mixer's choices: the
  fixed-point step, the resampler lag, the active-voice list, the bus chain
  and the loop wrap. If upstream changes any of these in `soloud.cpp`,
  `soloud_core_looping.cpp` or `soloud_bus.cpp`, change
  `soloud_fork_playback.h` and `soloud_core_playback_anchor.cpp` to match.
  When the engine cannot know the frame exactly (a source without a read
  cursor, a fader, a filter on the voice, more voices than the active limit,
  a bus that does not step one frame per output, render-ahead on), the
  anchor says `inexact` or `renderAhead` instead of guessing. A voice that lost
  its resample buffers has a stale leftover count until the next buffer map;
  anchors must predict the fresh block that map will assign. The web build
  returns `unsupported`. A repeating source mixes overlapping passes and has
  no single cursor, so its anchor is `inexact`; seeking keeps the repeat
  cursor's target frame. [`test/fork/run_playback_anchor_test.sh` renders
  every resampler, step, bus placement and state and checks each anchor
  against the samples actually mixed; `test/fork/playback_anchor_test.dart`
  checks the Dart side]
- **Player lifetime and plugin shutdown.** Upstream 5.6.0 uses counted device
  and operation pins instead of the old lifetime mutex. The fork plugin audio
  barrier uses an operation `PlayerPin` with `WaitForTeardown` through
  `withPlayerLifetimePin`; it cannot give up while the old device may mix.
  `disposeLocked` must accept pins again after installing the new Player and
  before shutting plugin hosts down. Otherwise a shutdown waiting for main
  deadlocks against main waiting in the plugin barrier.
  [`test/common/engine_lifecycle_test.sh` retains the fork's macOS shutdown
  regression and upstream's device/operation pin tests]
- **The loop gap lives in the source read.** `setLoopGap` makes
  `readSourceSamples_internal` hand the mixer silent source frames between
  the loop end and the wrap, so pause, play speed, render-ahead and mixing
  treat the gap like audio. Its three fields on `AudioSourceInstance` are
  part of the mix checkpoint. A gap of zero never enters that code.
  Upstream 5.6.0 loop fades must resume after the gap, and a pull stream
  waiting for data must not start one. Checkpoints retain both gap and fade
  state.
  [`test/fork/run_loop_gap_test.sh` counts the silent frames;
  `test/fork/loop_gap_engine_test.dart` checks the Dart side]
- **Safari call guard.** dart2wasm's strict-mode trampolines tail-call
  `Module_soloud._xxx`. In Safari (seen with JavaScriptCore 22625.2.8.11.9,
  Safari 27.2) f32/f64 arguments then reach the wasm export wrong, 1.0 as 0
  and other values as unrelated numbers; integer arguments and float results
  are intact. So `setGlobalVolume(1)` sets 0 and a dart2wasm app is silent.
  JavaScriptCore's machine code suggests the cause: with optimized wasm code
  further up the stack, the tail call leaves a stale register that the
  JS-to-wasm stub uses to unbox float arguments, so even a first call can be
  hit. `web/flutter_soloud_call_guard.js` wraps every
  wasm export that takes arguments so the final call into wasm is not a
  tail call; never shorten its wrapper to `return f.apply(...)`.
  `init_soloud.dart` must apply it before it sets `self.Module_soloud`, and
  initialization fails if it cannot. If upstream rewrites `init_soloud.dart`
  or changes how the glue exposes exports, put the two `// fork:` lines back
  and recompile `init_soloud.js`. The multi-threaded build's exports are
  Asyncify wrappers that already avoid the tail call, so the guard wraps
  none of them there. Drop the guard only after the check below is clean
  without it in the oldest Safari GPhil supports.
  [`test/fork/run_web_call_guard_test.sh` checks the guard on the real glue
  and the compiled initializer with node, and calls through dart2wasm
  trampolines in JavaScriptCore with and without the guard]

- **Web time stretch.** `ForkStretch` (`lib/fork_stretch.dart`) runs Signalsmith Stretch inside the same `Module_soloud` as the player, so it shares its heap.
  - *Ownership:* the C side owns every buffer. A handle is `(generation << 6) | slot`, so a disposed or stale handle is refused, never reused. Every export checks its ranges in 64-bit and returns -1 for bad arguments, -2 when memory runs out and -3 at a limit.
  - *Limits:* 1 to 8 channels, 8 kHz to 384 kHz, at most 2^20 frames per call, 32 sessions and 256 MiB of session buffers.
  - *Out of memory:* the build has no exceptions, so a failed `new` inside Signalsmith would abort the whole module. `gphil_stretch_create` first tries to allocate an estimate of the stretch's own memory. That probe pointer must stay `volatile`, or clang removes the unused `malloc`/`free` pair and assumes it succeeded.
  - *Heap views:* in the single-threaded build heap growth detaches old views; in the multi-threaded build old views keep their old length. The Dart side therefore calls `getValue` and takes a fresh `HEAPF32` before each read, and copies exactly its slice (`slice`, never `.toDart` on the shared buffer).
  - *Memory never shrinks:* wasm memory only grows, so the app should keep sessions and its cache bounded.
  - *Availability:* `ForkStretch.isAvailable` does not remember a `false` while `Module_soloud` is missing or still the MODULARIZE factory, so a late load is seen. It remembers the answer per module object, and needs every export and ABI version 2.
  - *If upstream changes the build:* keep `src/fork/*.cpp` in SOURCES, `getValue` and `HEAPF32` in `EXPORTED_RUNTIME_METHODS`, and `ALLOW_MEMORY_GROWTH`. The file includes `src/filters/signalsmith-stretch/` by a relative path.
  [`test/fork/run_web_stretch_test.sh` runs the C exports in node on both builds: create, process, seek, flush, dispose, argument checks, limits, heap growth and a full heap. It then runs `test/fork/web_stretch/main.dart` compiled with dart2js and dart2wasm against both builds through the Safari call guard, including a late load, missing exports and a wrong ABI version]

- **Web stream callbacks.** For each buffer or pull stream the web bindings publish `dartOn*Callback_<hash>` functions on `globalThis`. They are deleted when the source is disposed (`disposeSound`, `disposeAllSound`, `deinit`) and before a hash is reused, not when a voice stops: a stopped stream can play again. The C++ side (`audiobuffer.cpp`, `pull_buffer_stream.cpp`) calls them only when `typeof` is `function`, so a late event after disposal does nothing. One AudioWorklet path still logs that it found no function. If upstream renames a callback, update `_streamCallbackPrefixes`.
  [`test/fork/stream_callbacks_binding_test.dart`, with `flutter test --platform chrome`]

- **Group pause alignment.** `soloud_fork_group_pause.h` keeps advancing muted members with the audible peer's pause ramp. `DECLICK_GROUP_PAUSE` must count down in the ticking mix path and participate in `goesToPause`, fade completion, checkpoint journaling and stream user-pause ownership. Inaudibility alone must not complete this ramp; a virtual/held/starved/stopping voice keeps its earlier semantics. Single muted voices and all-silent groups pause immediately. [`test/fork/run_group_pause_alignment_test.sh` checks ten pause/resume cycles at 44.1/48 kHz, independent source consumption, real RELEASED PCM streams and actual channel audio after unmute; `test/common/declick_test.sh` retains upstream single-voice and control coverage]

- **Voice-group handoff.** `Soloud::handoffVoiceGroups` checks everything
  first and then changes both sides in one audio-mutex hold; nothing after the
  first change may fail. The body of upstream's `setPauseWithFade` is split
  out as `setVoicePauseWithFade_internal` in `soloud_core_faderops.cpp`, so
  the two share one ramp: when upstream changes `setPauseWithFade`, move the
  change there. `aRetroactive` is false for the handoff, so with the
  render-ahead ring on both sides change at the write head and leave no gap.
  `Player::handoffVoiceGroups` takes `sounds_mutex` before the audio mutex,
  keeps the same stream bookkeeping as `applyPauseState` in `src/player.cpp`,
  and calls `resumeEngine()` last, outside both.
  [`test/fork/run_voice_group_handoff_test.sh` checks the output against an
  uninterrupted voice at 44.1/48 kHz on a shared bus, with separate commands
  as a failing control, every rejection, and the export;
  `test/fork/voice_group_handoff_engine_test.dart` checks the Dart API]

- **Voice envelope.** `mixBus_internal` multiplies a voice's resampled output
  by its envelope before `panAndExpand`, and the envelope's cursor
  (`mEnvelopeSample`) advances by the output samples the voice produced in the
  pass, also without an envelope and while the voice ticks inaudibly. If
  upstream adds another way to consume a voice's source, it must advance the
  cursor too. The cursor is in the checkpoint, so a render-ahead rollback
  rewinds it; the envelope itself is not, so the audio mixed again uses the
  newest one. The formula uses `d / length` without a half-sample offset, to
  match GPhil's `StudioEdgeFades`: change both or neither. The Dart
  `VoiceFadeCurve` mirrors the C++ enum.
  [`test/fork/run_voice_envelope_test.sh` checks every sample against the
  formula, with pauses, scheduled starts, rollback and voice reuse;
  `test/fork/voice_envelope_engine_test.dart` checks the Dart API and
  `test/fork/voice_envelope_binding_test.dart`, with
  `flutter test --platform chrome`, the web binding]

## GPhil compatibility

- **Mocks.** GPhil mocks `SoLoud` with mocktail
  (for example `class _MockSoLoud extends Mock implements SoLoud`) and stubs fork members
  such as `scheduleVoiceGroupStartAt` and `requestAudioDeviceIdleStop`. Fork
  API members must stay instance members of `SoLoud` (not extensions), and
  `SoLoud` must stay implementable from another library.
  [`test/fork/soloud_implements_test.dart` does not compile otherwise]
- **Exception types.** Upstream can change which exception a call throws.
  In 5.4.0, calls before `init()` throw `SoLoudNotInitializedException`
  instead of `SoLoudBackendNotInitedException`; GPhil commit `d64036af`
  updated its tests for that. Read upstream's CHANGELOG ("Behaviour changes")
  and search GPhil for the old type names.
- **Behaviour.** GPhil's tests cover playback, recording and the master
  chain. Run them after every merge, even when the fork's own tests pass.
