// Group pauses must consume the same source frames for an audible voice and
// a ticking muted peer. Reported clocks alone can hide a dropped/read-ahead
// block, so check independent source counters and real RELEASED PCM streams.
// No audio hardware, assets, timers or sleeping: completion is mixer-driven.
#include "soloud.h"
#include "soloud_bus.h"
#include "audiobuffer/audiobuffer.h"
#include "../support/c_tests_checks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
constexpr unsigned kQuantum = 512;
constexpr double kFade = 0.005;

struct Feed {
  uint64_t consumed = 0;
  uint64_t available = UINT64_MAX;
  unsigned outputChannel = 2;
};

class CountInstance : public SoLoud::AudioSourceInstance {
 public:
  explicit CountInstance(Feed& feed) : feed_(feed) { mFadesGaps = true; }
  unsigned getAudio(float* out, unsigned n, unsigned stride) override {
    const unsigned given = static_cast<unsigned>(
        std::min<uint64_t>(n, feed_.available - feed_.consumed));
    for (unsigned c = 0; c < mChannels; ++c)
      for (unsigned i = 0; i < given; ++i)
        out[c * stride + i] = (feed_.outputChannel == 2 || feed_.outputChannel == c)
            ? static_cast<float>((feed_.consumed + i) % 997) / 4096.0f : 0.0f;
    feed_.consumed += given;
    return given;
  }
  bool hasEnded() override { return false; }
 private:
  Feed& feed_;
};

class CountSource : public SoLoud::AudioSource {
 public:
  Feed feed;
  explicit CountSource(unsigned rate) { mBaseSamplerate = rate; mChannels = 2; }
  ~CountSource() override { stop(); }
  SoLoud::AudioSourceInstance* createInstance() override {
    return new CountInstance(feed);
  }
};

struct Engine {
  SoLoud::Soloud s;
  explicit Engine(unsigned rate) {
    CHECK(s.init(0, SoLoud::Soloud::NULLDRIVER, rate, kQuantum, 2) ==
              SoLoud::SO_NO_ERROR, "null engine init");
  }
  ~Engine() { s.deinit(); }
  std::vector<float> mix(unsigned frames = kQuantum) {
    std::vector<float> out(frames * 2);
    s.mix(out.data(), frames);
    return out;
  }
  bool physicallyPaused(SoLoud::handle h) {
    s.lockAudioMutex_internal();
    const int slot = s.getVoiceFromHandle_internal(h);
    const bool paused = slot >= 0 &&
        (s.mVoice[slot]->mFlags & SoLoud::AudioSourceInstance::PAUSED);
    s.unlockAudioMutex_internal();
    return paused;
  }
};

SoLoud::handle group(Engine& e, SoLoud::handle a, SoLoud::handle b) {
  const auto g = e.s.createVoiceGroup();
  CHECK(e.s.addVoiceToGroup(g, a) == 0 && e.s.addVoiceToGroup(g, b) == 0,
        "create voice group");
  return g;
}

void samePosition(Engine& e, SoLoud::handle a, SoLoud::handle b,
                  unsigned rate, const char* phase) {
  const double delta = (e.s.getStreamPosition(a) -
                        e.s.getStreamPosition(b)) * rate;
  CHECK(std::fabs(delta) < 1e-6, "%s: reported offset %.9f frames", phase, delta);
}

// Including controls: both audible, zero fade, and single-voice semantics
// are not changed to make the mixed-visibility group pass.
void repeated(unsigned rate, float quietGain, double fade, bool mustTick) {
  Engine e(rate);
  CountSource a(rate), b(rate);
  a.feed.outputChannel = 0; b.feed.outputChannel = 1;
  const auto ah = e.s.play(a, quietGain, 0, true);
  const auto bh = e.s.play(b, 0.5f, 0, true);
  if (mustTick) {
    e.s.setInaudibleBehavior(ah, true, false);
    e.s.setInaudibleBehavior(bh, true, false);
  }
  const auto g = group(e, ah, bh);
  e.s.setPause(g, false);
  for (unsigned cycle = 0; cycle < 10; ++cycle) {
    for (unsigned i = 0; i < 5; ++i) e.mix();
    samePosition(e, ah, bh, rate, "before pause");
    CHECK(a.feed.consumed == b.feed.consumed,
          "before pause: actual source offset %lld frames",
          static_cast<long long>(b.feed.consumed - a.feed.consumed));
    e.s.setPauseWithFade(g, true, fade);
    CHECK(e.s.getPause(ah) && e.s.getPause(bh), "logical pause must be immediate");
    if (fade > 0) {
      CHECK(!e.physicallyPaused(ah) && !e.physicallyPaused(bh),
            "ticking group member physically paused before its peer's fade");
      CHECK(e.s.getFadeOutTimeLeft(ah) > 0 &&
            e.s.getFadeOutTimeLeft(g) > 0, "muted/group completion not pending");
      e.mix(64); // A partial ramp must not be mistaken for completion.
      CHECK(e.s.getFadeOutTimeLeft(ah) > 0 &&
            e.s.getFadeOutTimeLeft(g) > 0, "completion reported during ramp");
    }
    unsigned quanta = 0;
    while (e.s.getFadeOutTimeLeft(g) > 0 && quanta++ < 24) e.mix();
    CHECK(quanta < 24, "group fade never completes");
    CHECK(e.physicallyPaused(ah) && e.physicallyPaused(bh),
          "completion preceded physical group pause");
    samePosition(e, ah, bh, rate, "after pause");
    CHECK(a.feed.consumed == b.feed.consumed,
          "after pause cycle %u: actual source offset %lld frames", cycle,
          static_cast<long long>(b.feed.consumed - a.feed.consumed));
    const auto consumed = a.feed.consumed;
    const double position = e.s.getStreamPosition(ah);
    e.mix(); e.mix();
    CHECK(a.feed.consumed == consumed && b.feed.consumed == consumed,
          "source consumed after group completion");
    CHECK(e.s.getStreamPosition(ah) == position, "paused clock advances");
    e.s.setPauseWithFade(g, false, fade);
  }
  // Unmute after repeated pauses: both instances must next supply identical
  // source frames, not merely have equal published clocks.
  e.s.setVolume(ah, 0.5f);
  for (unsigned i = 0; i < 5; ++i) {
    const auto out = e.mix();
    if (i >= 2)
      for (unsigned frame = 0; frame < kQuantum; ++frame)
        CHECK(std::fabs(out[frame * 2] - out[frame * 2 + 1]) < 1e-6,
              "actual channel audio differs after unmute at frame %u", frame);
    CHECK(a.feed.consumed == b.feed.consumed, "actual sources diverge after unmute");
    samePosition(e, ah, bh, rate, "after unmute");
  }
  e.s.stop(g);
  e.s.destroyVoiceGroup(g);
}

void immediateAndExcluded(unsigned rate) {
  // One muted ticking voice, and an entirely silent group: no reason to wait.
  for (bool grouped : {false, true}) {
    Engine e(rate);
    CountSource a(rate), b(rate);
    const auto ah = e.s.play(a, 0); const auto bh = e.s.play(b, 0);
    e.s.setInaudibleBehavior(ah, true, false);
    e.s.setInaudibleBehavior(bh, true, false);
    const auto g = group(e, ah, bh);
    e.mix(); e.mix();
    const auto ac = a.feed.consumed, bc = b.feed.consumed;
    e.s.setPauseWithFade(grouped ? g : ah, true, kFade);
    CHECK(e.physicallyPaused(ah) && e.s.getFadeOutTimeLeft(ah) == 0,
          "single/all-silent pause must be immediate");
    if (grouped) CHECK(e.physicallyPaused(bh) && e.s.getFadeOutTimeLeft(g) == 0,
                       "all-silent group waits");
    e.mix();
    CHECK(a.feed.consumed == ac && (!grouped || b.feed.consumed == bc),
          "immediate pause still consumes");
    e.s.stopAll(); e.s.destroyVoiceGroup(g);
  }
  // Delayed/scheduled members and children of a held bus do not start just
  // because an audible group peer is fading. A virtual voice cannot mix.
  // A normal 2D voice at gain zero is still read, as checked in repeated().
  for (unsigned kind = 0; kind < 4; ++kind) {
    Engine e(rate);
    CountSource audible(rate), other(rate);
    SoLoud::Bus bus;
    const auto ah = e.s.play(audible, 0.5f);
    SoLoud::handle bh = 0, busHandle = 0;
    if (kind == 0) {
      bh = e.s.play(other, 0); e.s.setDelaySamples(bh, rate);
    } else if (kind == 1) {
      bh = e.s.playScheduled(1.0, other, 0);
    } else if (kind == 2) {
      busHandle = e.s.play(bus, 1, 0, true); bh = bus.play(other, 0);
    } else {
      bh = e.s.play(other, 0.25f);
    }
    e.s.setInaudibleBehavior(bh, kind != 3, false);
    if (kind == 3) e.s.setMaxActiveVoiceCount(1);
    e.mix(); e.mix();
    const auto g = group(e, ah, bh);
    const auto count = other.feed.consumed;
    e.s.setPauseWithFade(g, true, kFade);
    e.mix(); e.mix(); e.mix();
    CHECK(e.physicallyPaused(bh) && e.s.getFadeOutTimeLeft(bh) == 0,
          "excluded member %u waits", kind);
    CHECK(other.feed.consumed == count, "excluded member %u consumes", kind);
    e.s.stopAll(); e.s.destroyVoiceGroup(g);
  }
  // A member already stopping must end; a starved member stays paused.
  for (bool starved : {false, true}) {
    Engine e(rate);
    CountSource a(rate), b(rate);
    if (starved) b.feed.available = 512;
    const auto ah = e.s.play(a, 0.5f); const auto bh = e.s.play(b, 0.25f);
    e.s.setInaudibleBehavior(bh, true, false);
    e.mix(); e.mix(); e.mix();
    const auto g = group(e, ah, bh);
    if (starved) {
      e.s.lockAudioMutex_internal();
      e.s.pauseStarvedVoice_internal(e.s.mVoice[e.s.getVoiceFromHandle_internal(bh)]);
      e.s.unlockAudioMutex_internal();
    } else e.s.stopWithFade(bh, kFade);
    e.s.setPauseWithFade(g, true, kFade);
    e.mix(); e.mix(); e.mix();
    CHECK(starved ? e.physicallyPaused(bh) : !e.s.isValidVoiceHandle(bh),
          "group pause changes starved/stop semantics");
    e.s.stopAll(); e.s.destroyVoiceGroup(g);
  }
}

void releasedStream(unsigned rate) {
  Engine e(rate);
  CountSource audible(rate);
  SoLoud::BufferStream stream;
  CHECK(stream.setBufferStream(nullptr, nullptr, 8 * 1024 * 1024,
            BufferingType::RELEASED, 0.1,
            {rate, 2, 4, BufferType::PCM_F32LE}) == PlayerErrors::noError,
        "initialize real released stream");
  const std::vector<float> pcm(rate * 4 * 2, 0.125f);
  CHECK(stream.addData(pcm.data(), static_cast<unsigned>(pcm.size() * sizeof(float)))
            == PlayerErrors::noError, "feed real released PCM stream");
  const auto ah = e.s.play(audible, 0.5f, 0, true);
  const auto sh = e.s.play(stream, 0, 0, true);
  e.s.setInaudibleBehavior(sh, true, false);
  const auto g = group(e, ah, sh);
  e.s.setPause(g, false);
  for (unsigned cycle = 0; cycle < 10; ++cycle) {
    for (unsigned i = 0; i < 5; ++i) e.mix();
    e.s.setPauseWithFade(g, true, kFade);
    unsigned quanta = 0;
    while (e.s.getFadeOutTimeLeft(g) > 0 && quanta++ < 24) e.mix();
    CHECK(quanta < 24 && e.physicallyPaused(sh), "released stream pause completion");
    CHECK(stream.mBytesConsumed.load() == audible.feed.consumed * 2 * sizeof(float),
          "released stream consumed %llu bytes, audible %llu frames, cycle %u",
          static_cast<unsigned long long>(stream.mBytesConsumed.load()),
          static_cast<unsigned long long>(audible.feed.consumed), cycle);
    // RELEASED instances reset their raw voice mStreamPosition on every
    // read. Player reports the stream consumption position for this format.
    CHECK(std::fabs(stream.getStreamTimeConsumed() * rate -
                    audible.feed.consumed) < 1e-6,
          "released stream consumption position differs");
    const auto bytes = stream.mBytesConsumed.load();
    e.mix(); CHECK(stream.mBytesConsumed.load() == bytes, "paused stream drops data");
    e.s.setPauseWithFade(g, false, kFade);
  }
  e.s.setVolume(sh, 0.5f); e.mix(); e.mix();
  CHECK(stream.mBytesConsumed.load() == audible.feed.consumed * 2 * sizeof(float),
        "released stream audio differs after unmute");
  CHECK(std::fabs(stream.getStreamTimeConsumed() * rate -
                  audible.feed.consumed) < 1e-6,
        "released stream consumption position differs after unmute");
  e.s.stopAll(); e.s.destroyVoiceGroup(g);
}

void mutedDuringFade(unsigned rate) {
  Engine e(rate);
  CountSource a(rate), b(rate);
  const auto ah = e.s.play(a, 0); const auto bh = e.s.play(b, 0.5f);
  e.s.setInaudibleBehavior(ah, true, false);
  e.s.setInaudibleBehavior(bh, true, false);
  const auto g = group(e, ah, bh);
  e.mix(); e.mix();
  e.s.setPauseWithFade(g, true, 0.04);
  e.mix(64);
  e.s.setVolume(g, 0); // Both still tick; changing visibility must not split them.
  unsigned quanta = 0;
  while (e.s.getFadeOutTimeLeft(g) > 0 && quanta++ < 24) {
    e.mix();
    CHECK(a.feed.consumed == b.feed.consumed, "muting mid-pause splits source reads");
    samePosition(e, ah, bh, rate, "muting during group pause");
  }
  CHECK(quanta < 24 && e.physicallyPaused(ah) && e.physicallyPaused(bh),
        "muted group never completes");
  e.s.stopAll(); e.s.destroyVoiceGroup(g);
}

void releasedStarvesDuringFade(unsigned rate) {
  Engine e(rate);
  CountSource audible(rate);
  SoLoud::BufferStream stream;
  CHECK(stream.setBufferStream(nullptr, nullptr, 8 * 1024 * 1024,
            BufferingType::RELEASED, 0.1,
            {rate, 2, 4, BufferType::PCM_F32LE}) == PlayerErrors::noError,
        "initialize starvable released stream");
  const std::vector<float> pcm(1024 * 2, 0.125f);
  CHECK(stream.addData(pcm.data(), static_cast<unsigned>(pcm.size() * sizeof(float)))
            == PlayerErrors::noError, "feed starvable stream");
  const auto ah = e.s.play(audible, 0.5f, 0, true);
  const auto sh = e.s.play(stream, 0, 0, true);
  e.s.setInaudibleBehavior(sh, true, false);
  const auto g = group(e, ah, sh);
  e.s.setPause(g, false); e.mix(); e.mix();
  CHECK(stream.mBytesConsumed == pcm.size() * sizeof(float), "consume initial PCM");
  e.s.setPauseWithFade(g, true, 0.04);
  CHECK(e.s.getFadeOutTimeLeft(sh) > 0, "starvable peer must initially follow");
  e.mix(); e.mix();
  CHECK(e.physicallyPaused(sh) && e.s.getFadeOutTimeLeft(sh) == 0,
        "starvation strands the group's completion ramp");
  CHECK(e.s.getFadeOutTimeLeft(g) > 0, "audible peer fade ended prematurely");
  unsigned quanta = 0;
  while (e.s.getFadeOutTimeLeft(g) > 0 && quanta++ < 24) e.mix();
  CHECK(quanta < 24 && e.s.getFadeOutTimeLeft(g) == 0,
        "starved group never completes");
  CHECK(stream.addData(pcm.data(), static_cast<unsigned>(pcm.size() * sizeof(float)))
            == PlayerErrors::noError, "refill user-paused stream");
  e.s.lockAudioMutex_internal();
  const auto* instance = static_cast<SoLoud::BufferStreamInstance*>(
      e.s.mVoice[e.s.getVoiceFromHandle_internal(sh)]);
  CHECK(!instance->mPausedForBuffering.load(),
        "user group pause became an automatic buffering pause");
  e.s.unlockAudioMutex_internal();
  CHECK(e.physicallyPaused(sh), "delivery resumed a user group pause");
  e.s.stopAll(); e.s.destroyVoiceGroup(g);
}
}  // namespace

int main(int argc, char** argv) {
  ctest::parseArgs(argc, argv);
  for (unsigned rate : {44100u, 48000u}) {
    if (ctest::selected("repeated")) {
      for (bool mustTick : {false, true})
        for (float gain : {0.0f, 0.5f})
          for (double fade : {0.0, kFade}) repeated(rate, gain, fade, mustTick);
    }
    if (ctest::selected("semantics")) immediateAndExcluded(rate);
    if (ctest::selected("released")) {
      releasedStream(rate);
      releasedStarvesDuringFade(rate);
    }
    if (ctest::selected("muted_during_fade")) mutedDuringFade(rate);
  }
  return ctest::summary("group_pause_alignment_test");
}
