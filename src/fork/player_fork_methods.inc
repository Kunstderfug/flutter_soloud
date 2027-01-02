// Player's fork-only public methods, kept out of the upstream src/player.h,
// which includes this file inside `class Player`'s public section. Declarations
// only. Bodies: src/capture/capture_session.cpp (capture),
// src/fork/player_voice_group.cpp (voice-group start),
// src/fork/player_playback_anchor.cpp (playback anchors),
// src/fork/player_voice_envelope.cpp (voice envelopes),
// src/fork/loaded_source_loudness.cpp (loaded-source loudness) and src/player.cpp
// (requestAudioDeviceIdleStop, which is part of the device-lifecycle
// scheduler there).
//
// No include guard: it is meant to be included exactly once, by player.h.

  // Native capture.

  /// @brief Enumerate OS capture/input devices. Static for the same reason as
  /// [listPlaybackDevices]: it must not depend on engine lifetime.
  /// [withNativeChannels] also asks each device for its input channels;
  /// otherwise nativeChannels is 0.
  static std::vector<CaptureDevice>
  listCaptureDevices(bool withNativeChannels = false, bool routed = false);

  /// @brief Start recording the native miniaudio capture device to a WAV file.
  PlayerErrors startCapture(const std::string &filePath,
                            unsigned int sampleRate,
                            unsigned int channels,
                            unsigned int bufferSizeFrames,
                            float inputGainDb,
                            int captureDeviceID,
                            const std::string &mirrorFilePath,
                            const CaptureFormat &format,
                            CaptureStartInfo *info);

  /// @brief Start native capture and a SoLoud voice from one native command.
  PlayerErrors startCaptureAndPlay(const std::string &filePath,
                                   unsigned int soundHash,
                                   unsigned int busId,
                                   unsigned int sampleRate,
                                   unsigned int channels,
                                   unsigned int bufferSizeFrames,
                                   float volume,
                                   float pan,
                                   double startAtSeconds,
                                   bool looping,
                                   double loopingStartAt,
                                   float inputGainDb,
                                   int captureDeviceID,
                                   const std::string &mirrorFilePath,
                                   const CaptureFormat &format,
                                   CapturePlaybackStartInfo *info);

  /// @brief Stop recording the native miniaudio capture device.
  PlayerErrors stopCapture(CaptureStopInfo *info);

  /// @brief Cancel recording and delete the partially written WAV file.
  PlayerErrors cancelCapture();

  /// @brief Return true if miniaudio capture is active.
  bool isCaptureRecording() const;

  /// @brief Capture a same-clock snapshot from the active capture session.
  PlayerErrors getCaptureClockSnapshot(CaptureClockInfo *info) const;

  /// @brief Capture the current input level from the active capture session.
  PlayerErrors getCaptureLevelSnapshot(CaptureLevelInfo *info);

  // V4 operations share one device and clock across lanes.
  PlayerErrors startMulti(const CaptureLaneConfig *lanes, unsigned count,
      unsigned sampleRate, unsigned bufferSizeFrames, int captureDeviceID,
      const CaptureFormat &format, CaptureStartInfo *info);
  PlayerErrors stopMulti(unsigned capacity, CaptureBatch<CaptureStopInfo> *out);
  PlayerErrors levelsMulti(unsigned capacity, CaptureBatch<CaptureLevelInfo> *out);
  PlayerErrors healthSnapshotMulti(unsigned capacity, CaptureBatch<CaptureHealthInfo> *out) const;
  CaptureControlResult pauseMulti(unsigned capacity, CaptureBatch<CapturePauseInfo> *out);
  PlayerErrors isCaptureRunningForMonitor() const;

  /// @brief How the running take's files are doing. Any thread, any time while
  /// the player exists.
  PlayerErrors getCaptureHealth(CaptureHealthInfo *info) const;

  /// @brief Input latency of the active capture session in seconds, or 0.0
  /// when nothing is recording or the back end does not report it.
  double getCaptureInputLatency() const;

  /// @brief Pause the active capture session: stop keeping input, release
  /// the input device where possible and flush the WAV file. Files stay open.
  CaptureControlResult pauseCapture(CapturePauseInfo *info);

  /// @brief Resume a paused capture session. New input follows the last
  /// frame kept before the pause; nothing is written for the paused time.
  CaptureControlResult resumeCapture(CaptureResumeInfo *info);

  // Engine power.

  /// Queue a one-shot output stop when the application has proved domain idle,
  /// even if empty buses or paused transport resources remain alive. This does
  /// not mutate voices or suppress future starts. Requires a finite idle policy.
  bool requestAudioDeviceIdleStop();

  // Voice groups.

  /// @brief Atomically schedule every prepared member of a voice group at one
  /// absolute engine deadline.
  ///
  /// All validation and the successful delay/unpause commit happen under one
  /// audio mutex. Any failure leaves the voices and group unchanged.
  VoiceGroupStartResult scheduleVoiceGroupStartAt(
      SoLoud::handle voiceGroupHandle,
      SoLoud::handle requiredMainHandle,
      int expectedMemberCount,
      double engineDeadline);

  /// @brief Pause the [outgoing] voices at the end of a fade to silence and
  /// release the paused [incoming] ones with a fade in of the same length, in
  /// one audio-mutex hold. Any error leaves every voice unchanged, and after
  /// the voices have changed the result is always noError.
  PlayerErrors handoffVoiceGroups(const SoLoud::handle *outgoing,
                                  unsigned int outgoingCount,
                                  const SoLoud::handle *incoming,
                                  unsigned int incomingCount,
                                  double fadeTime);

  // Playback anchors.

  /// @brief Under one audio-mutex hold, where each voice's next unread source
  /// frame is heard on the engine timeline. [values] gets
  /// SoLoud::PLAYBACK_ANCHOR_VALUES doubles per handle, [states] one
  /// PlaybackAnchorState per handle.
  PlayerErrors getPlaybackAnchors(const SoLoud::handle *handles,
                                  unsigned int count,
                                  double *engineTime,
                                  double *values,
                                  int *states);

  /// @brief [seek] with a double time, so a far position lands on its exact
  /// source frame. Same checks as [seek].
  PlayerErrors seekPrecise(SoLoud::handle handle, double seconds);

  PlayerErrors seekFrame(SoLoud::handle handle, uint64_t frame);

  /// @brief Set the silence between two loops of a voice or a voice group, in
  /// seconds, clamped to 0..5. An ended voice is ignored.
  PlayerErrors setLoopGap(SoLoud::handle handle, double seconds);

  /// @brief Give one voice a sample-accurate envelope: clip gain, fades and
  /// loop-boundary ramps (soloud_fork_voice_envelope.h).
  PlayerErrors setVoiceEnvelope(SoLoud::handle handle,
                                const SoLoud::VoiceEnvelope &envelope);

  /// @brief Take the envelope of a voice away.
  PlayerErrors clearVoiceEnvelope(SoLoud::handle handle);

  // Loaded-source loudness (src/fork/loaded_source_loudness.cpp).

  /// @brief The next process-unique load serial for addSound(): 1, 2, ...,
  /// never reused, not even by a new engine. Saturates: once the counter is
  /// spent it returns 0 ("no identity"), and loads still succeed.
  static uint64_t nextLoadedSourceSerial() noexcept;

  /// @brief Describe the float PCM sound [soundHash] keeps in memory: a Wav,
  /// or a complete PRESERVED float BufferStream. Mono or stereo only. Never
  /// waits: busy when sounds_mutex or the stream's buffer mutex is taken.
  LoadedSourceLoudnessStatus getLoadedSourcePcmInfo(unsigned int soundHash,
                                                    uint64_t &serial,
                                                    uint64_t &generation,
                                                    unsigned int &sampleRate,
                                                    unsigned int &channels,
                                                    unsigned int &frameCount);

  /// @brief Measure one step of BS.1770 K-weighted channel-summed power in
  /// [binFrames] bins over frames [startFrame, startFrame + frameCount) of
  /// the sound pinned by [serial] and [generation]. [filterState] (8 doubles,
  /// two channels of two biquads) carries the filter from the step before
  /// and receives it after. All or nothing: on any status but ok neither
  /// [filterState] nor [outPowers] changes. Never waits for a lock and never
  /// touches the audio mutex, the voices or the sound.
  LoadedSourceLoudnessStatus measureLoadedSourceLoudness(
      unsigned int soundHash,
      uint64_t serial,
      uint64_t generation,
      unsigned int startFrame,
      unsigned int frameCount,
      unsigned int binFrames,
      double *filterState,
      double *outPowers,
      unsigned int maxPowers,
      unsigned int &powersWritten);
