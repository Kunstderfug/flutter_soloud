// Force a buffer between reading the clock and installing a countdown if
// scheduling ever releases the audio mutex between those operations.
#include "soloud.h"
#include "soloud_audiosource.h"
#include "../support/c_tests_checks.h"
#include <algorithm>

namespace {
constexpr unsigned rate = 48000, block = 256, split = 73;

struct Constant : SoLoud::AudioSource {
  struct Instance : SoLoud::AudioSourceInstance {
    unsigned getAudio(float *out, unsigned frames, unsigned) override {
      std::fill_n(out, frames, 0.25f);
      return frames;
    }
    bool hasEnded() override { return false; }
  };
  Constant() { mChannels = 1; mBaseSamplerate = rate; }
  Instance *createInstance() override { return new Instance; }
};

SoLoud::Soloud *pendingMixer;
void renderOnUnlock(unsigned *, double) {
  float out[2 * block];
  pendingMixer->setVoiceEndedCallback(nullptr);
  pendingMixer->mix(out, block);
  pendingMixer = nullptr;
}

void schedule(bool fade, bool group) {
  SoLoud::Soloud s;
  Constant source;  // Its destructor calls back into the engine.
  CHECK(s.init(0, SoLoud::Soloud::NULLDRIVER, rate, 512, 2) ==
            SoLoud::SO_NO_ERROR, "null backend");
  s.setMainResampler(SoLoud::Soloud::RESAMPLER_POINT);
  // Pan at creation so a pan ramp cannot bleed into the other channel.
  const auto left = s.play(source, 1, -1, true);
  const auto right = s.play(source, 1, 1, true);
  s.setPause(left, false);
  auto outgoing = left;
  if (group) {
    outgoing = s.createVoiceGroup();
    s.addVoiceToGroup(outgoing, left);
    const auto layer = s.play(source, 1, -1, true);
    s.setPause(layer, false);
    s.addVoiceToGroup(outgoing, layer);
  }
  const auto incoming = s.createVoiceGroup();
  s.addVoiceToGroup(incoming, right);
  float out[2 * block];
  s.mix(out, block);
  const double deadline = s.getEngineTime() + double(block + split) / rate;

  // The null driver has no background thread. Seed one pending notification
  // before scheduling so the first unlock dispatches it synchronously.
  pendingMixer = &s;
  s.setVoiceEndedCallback(renderOnUnlock);
  s.mEndedVoiceQueue[0] = {0, 0};
  s.mEndedVoiceCount = 1;
  if (fade) {
    s.scheduleFadeAt(outgoing, deadline, 0, 0.01, true);
    s.lockAudioMutex_internal();
    const int slot = s.getVoiceFromHandle_internal(left);
    CHECK(slot >= 0, "outgoing voice stopped before the fade");
    if (slot >= 0) {
      const auto *voice = s.mVoice[slot];
      CHECK(voice->mStopSamplesLeft == split + rate / 100,
            "fade stop in %lld frames", voice->mStopSamplesLeft);
      CHECK(std::fabs(voice->mVolumeFader.mStartTime - deadline) < 0.5 / rate,
            "fade starts at %.9f instead of %.9f",
            voice->mVolumeFader.mStartTime, deadline);
    }
    s.unlockAudioMutex_internal();
  } else {
    s.scheduleStopAt(outgoing, deadline);
  }
  CHECK(!pendingMixer, "no mix at first unlock");
  if (!fade) {
    CHECK(s.scheduleVoiceGroupStartAt(incoming, right, 1, deadline) ==
              SoLoud::VOICE_GROUP_START_SUCCESS, "start incoming");
    s.mix(out, block);
    for (unsigned i = 0; i < block; ++i) {
      const bool l = std::fabs(out[2 * i]) > 0.0001f;
      const bool r = std::fabs(out[2 * i + 1]) > 0.0001f;
      const bool exact = l == (i < split) && r == (i >= split);
      CHECK(exact, "frame %u (split %u): left %d, right %d", i, split, l, r);
      if (!exact) break;
    }
  }
  s.deinit();
}
}  // namespace

int main(int argc, char **argv) {
  ctest::parseArgs(argc, argv);
  if (ctest::selected("single")) schedule(false, false);
  if (ctest::selected("group")) schedule(false, true);
  if (ctest::selected("fade")) schedule(true, true);
  return ctest::summary("schedule_stop_atomicity_test");
}
