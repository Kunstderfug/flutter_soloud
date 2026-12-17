// Soloud::handoffVoiceGroups: one lock hold pauses the outgoing voices behind
// a fade and releases the incoming ones. Measured on the mixer's output with
// real RELEASED PCM BufferStreams on a shared bus, then through the C export
// and the Player. Null backends only: no audio hardware, assets or sleeping.
#include "bindings.h"
#include "fork/fork_bindings.h"
#include "player.h"
#include "soloud.h"
#include "soloud_bus.h"
#include "soloud_wav.h"
#include "audiobuffer/audiobuffer.h"
#include "../support/c_tests_checks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

extern "C" std::unique_ptr<Player> &player;

namespace {
using Handle = SoLoud::handle;
using Voice = SoLoud::AudioSourceInstance;
using Signal = std::vector<float>;

constexpr unsigned kQuantum = 128;  // A bus refills every 512 frames.
constexpr double kFade = 0.010;
constexpr unsigned kFrameBytes = 2 * sizeof(float);

struct Scene {
  SoLoud::Soloud s;
  SoLoud::Bus bus;
  const unsigned rate;
  Handle busVoice = 0;

  explicit Scene(unsigned r, bool ring = false) : rate(r) {
    if (ring) s.setRenderAheadConfig(512, 4096);
    CHECK(s.init(0, SoLoud::Soloud::NULLDRIVER, rate, 512, 2) ==
              SoLoud::SO_NO_ERROR, "null engine init");
    bus.mBaseSamplerate = static_cast<float>(rate);
    busVoice = s.play(bus, 1, 0, true);
    s.setPanAbsolute(busVoice, 1, 1);
    s.setPause(busVoice, false);
  }
  ~Scene() { s.stopAll(); s.deinit(); }

  Signal mix(unsigned frames) {
    Signal out(frames * 2);
    for (unsigned i = 0; i < frames; i += kQuantum)
      s.mix(out.data() + i * 2, std::min(frames - i, kQuantum));
    return out;
  }
  Voice *voice(Handle h) {
    const int slot = s.getVoiceFromHandle_internal(h);
    return slot < 0 ? nullptr : s.mVoice[slot];
  }
  bool paused(Handle h) {
    s.lockAudioMutex_internal();
    const Voice *v = voice(h);
    const bool result = v && (v->mFlags & Voice::PAUSED);
    s.unlockAudioMutex_internal();
    return result;
  }
};

// One stereo stem, or a muted main that must tick plus a left and a right one.
struct Layers {
  Scene &e;
  std::vector<std::unique_ptr<SoLoud::BufferStream>> streams;
  std::vector<Handle> voices;

  // A 440 Hz sine from source frame `from`; `tone` false: a constant level.
  Layers(Scene &scene, unsigned count, float level, bool tone, unsigned from,
         unsigned frames = 48000) : e(scene) {
    for (unsigned i = 0; i < count; ++i) {
      Signal pcm(frames * 2);
      for (unsigned f = 0; f < frames; ++f)
        for (unsigned c = 0; c < 2; ++c)
          if (i == 0 || i == c + 1)
            pcm[f * 2 + c] = level * (tone
                ? static_cast<float>(std::sin(2 * M_PI * 440 * (from + f) / e.rate))
                : 1.0f);
      streams.emplace_back(new SoLoud::BufferStream);
      CHECK(streams[i]->setBufferStream(nullptr, nullptr, 8 * 1024 * 1024,
                BufferingType::RELEASED, 0.1,
                {e.rate, 2, 4, BufferType::PCM_F32LE}) == PlayerErrors::noError,
            "released stream");
      CHECK(streams[i]->addData(pcm.data(),
                static_cast<unsigned>(pcm.size() * sizeof(float))) ==
                PlayerErrors::noError, "feed stream");
      voices.push_back(e.bus.play(*streams[i], count > 1 && i == 0 ? 0.0f : 1.0f,
                                  0, true));
      e.s.setInaudibleBehavior(voices[i], true, false);
    }
  }
  uint64_t consumed(unsigned i = 0) const {
    return streams[i]->mBytesConsumed.load() / kFrameBytes;
  }
  void release() { for (Handle h : voices) e.s.setPause(h, false); }
  void aligned(const char *when) const {
    for (unsigned i = 1; i < streams.size(); ++i)
      CHECK(consumed(i) == consumed(0), "%s: layer %u is %lld frames off", when,
            i, static_cast<long long>(consumed(i) - consumed(0)));
  }
};

SoLoud::VoiceGroupHandoffResult handoff(Scene &e, const std::vector<Handle> &out,
                                        const std::vector<Handle> &in,
                                        double fade, bool fadeOut = true) {
  return e.s.handoffVoiceGroups(out.data(), static_cast<unsigned>(out.size()),
                                in.data(), static_cast<unsigned>(in.size()),
                                fade, fadeOut);
}

// What the mixer makes of a steady source: centre pan scales it, so levels are
// compared with the output and not with the samples.
double steady(unsigned rate, float level) {
  Scene e(rate);
  Layers a(e, 1, level, false, 0);
  a.release();
  const double out = std::fabs(e.mix(4096).back());
  CHECK(out > level * 0.5 && out <= level, "steady output %.6f", out);
  return out;
}

struct Range { double low = 1e9, high = 0; };
Range range(const Signal &x) {
  Range r;
  for (float v : x) {
    r.low = std::min<double>(r.low, std::fabs(v));
    r.high = std::max<double>(r.high, std::fabs(v));
  }
  return r;
}

// The bus refills inside the gap between two separate commands in one of the
// four phases, which is what a pair of calls risks and the handoff removes.
void refillBoundary(unsigned rate, unsigned count) {
  constexpr float kSource = 0.6f;
  const double level = steady(rate, kSource);
  for (double fade : {0.0, kFade}) {
    double worstSplit = 0;
    for (unsigned phase = 0; phase < 512; phase += kQuantum) {
      for (bool split : {true, false}) {
        Scene e(rate);
        Layers a(e, count, kSource, false, 0);
        a.release();
        e.mix(8192 + phase);
        Layers b(e, count, kSource, false, 0);
        Signal x;
        if (split) {
          for (Handle h : b.voices) e.s.setPauseWithFade(h, false, fade);
          x = e.mix(kQuantum);
          for (Handle h : a.voices) e.s.setPauseWithFade(h, true, fade);
        } else {
          CHECK(handoff(e, a.voices, b.voices, fade) ==
                    SoLoud::VOICE_GROUP_HANDOFF_SUCCESS, "handoff");
        }
        const Signal rest = e.mix(4096);
        x.insert(x.end(), rest.begin(), rest.end());
        const Range r = range(x);
        if (split) {
          worstSplit = std::max(worstSplit, r.high);
          continue;
        }
        CHECK(r.high <= level + 1e-5, "phase %u: peak %.6f", phase, r.high);
        // The voice resampler starts each new voice with two silent frames;
        // behind a fade they are at its first two steps.
        unsigned low = 0;
        for (size_t i = 0; i < x.size(); i += 2)
          low += std::fabs(x[i]) < level * 0.98 || std::fabs(x[i + 1]) < level * 0.98;
        CHECK(low <= (fade > 0 ? 0u : 2u), "phase %u: %u low frames, floor %.6f",
              phase, low, r.low);
        for (Handle h : a.voices)
          CHECK(e.paused(h) && e.s.getFadeOutTimeLeft(h) == 0, "old still runs");
        for (Handle h : b.voices) CHECK(!e.paused(h), "new still paused");
      }
    }
    CHECK(worstSplit > level * 1.9,
          "failing control: split commands must double the level, peaked %.6f",
          worstSplit);
    NOTE("%u Hz, %u voices, fade %.3f: split commands peak at %.6f, level %.6f",
         rate, count, fade, worstSplit, level);
  }
}

// The new streams continue the old tone, so the output must be the tone an
// engine without a handoff plays.
void continuesTone(unsigned rate, unsigned count) {
  double worst = 0;
  for (unsigned phase = 0; phase < 512; phase += kQuantum) {
    Scene e(rate), reference(rate);
    Layers a(e, count, 0.9f, true, 0);
    Layers r(reference, count, 0.9f, true, 0);
    a.release(); r.release();
    e.mix(8192 + phase); reference.mix(8192 + phase);
    Layers b(e, count, 0.9f, true, static_cast<unsigned>(a.consumed()));
    CHECK(handoff(e, a.voices, b.voices, kFade) ==
              SoLoud::VOICE_GROUP_HANDOFF_SUCCESS, "handoff");
    const Signal x = e.mix(4096), want = reference.mix(4096);
    for (size_t i = 0; i < x.size(); ++i)
      worst = std::max<double>(worst, std::fabs(x[i] - want[i]));
    CHECK(range(x).high <= 0.9 + 1e-5, "tone clips at %.6f", range(x).high);
    a.aligned("old tone"); b.aligned("new tone");
  }
  CHECK(worst < 0.005, "differs from the uninterrupted tone by %.6f", worst);
  NOTE("%u Hz, %u voices: largest difference from the reference %.8f", rate,
       count, worst);
}

// A muted main and its audible layers stay on the same source frame through
// repeated handoffs in both directions.
void silentMain(unsigned rate) {
  const double level = steady(rate, 0.25f);
  Scene e(rate);
  Layers a(e, 3, 0.25f, false, 0, rate * 3), b(e, 3, 0.25f, false, 0, rate * 3);
  a.release();
  for (unsigned cycle = 0; cycle < 10; ++cycle) {
    Layers &out = cycle % 2 ? b : a, &in = cycle % 2 ? a : b;
    e.mix(2048 + cycle * kQuantum);
    CHECK(handoff(e, out.voices, in.voices, kFade) ==
              SoLoud::VOICE_GROUP_HANDOFF_SUCCESS, "handoff %u", cycle);
    for (Handle h : out.voices) {
      CHECK(e.s.getPause(h), "the old side must read as paused at once");
      CHECK(!e.paused(h), "cycle %u: a layer stopped before its peers", cycle);
    }
    for (Handle h : in.voices) CHECK(!e.s.getPause(h), "new side reads paused");
    const Signal x = e.mix(2048);
    CHECK(range(x).high <= level + 1e-5, "cycle %u peaks at %.6f", cycle, range(x).high);
    out.aligned("old layers"); in.aligned("new layers");
    const uint64_t stopped = out.consumed();
    e.mix(1024);
    CHECK(out.consumed() == stopped, "a paused layer consumes");
  }
}

// What a rejected call must not change.
struct State {
  unsigned flags, action, left, delay;
  float gain, target;
  double delaySamples, stopLeft;
  int stopActive, pauseActive;
  uint64_t consumed;
  bool operator==(const State &o) const {
    return flags == o.flags && action == o.action && left == o.left &&
        delay == o.delay && gain == o.gain && target == o.target &&
        delaySamples == o.delaySamples && stopLeft == o.stopLeft &&
        stopActive == o.stopActive && pauseActive == o.pauseActive &&
        consumed == o.consumed;
  }
};
std::vector<State> state(Scene &e, const std::vector<const Layers *> &groups) {
  std::vector<State> result;
  e.s.lockAudioMutex_internal();
  for (const Layers *g : groups)
    for (unsigned i = 0; i < g->voices.size(); ++i)
      if (const Voice *v = e.voice(g->voices[i]))
        result.push_back({static_cast<unsigned>(v->mFlags),
            static_cast<unsigned>(v->mDeclickAction),
            static_cast<unsigned>(v->mDeclickSamplesLeft),
            static_cast<unsigned>(v->mDeclickDelaySamples), v->mDeclickGain,
            v->mDeclickTarget, static_cast<double>(v->mDelaySamples),
            static_cast<double>(v->mStopSamplesLeft), v->mStopScheduler.mActive,
            v->mPauseScheduler.mActive, g->consumed(i)});
  e.s.unlockAudioMutex_internal();
  return result;
}

void rejects(unsigned rate) {
  Scene e(rate), reference(rate);
  Layers a(e, 3, 0.25f, true, 0), b(e, 3, 0.25f, true, 0);
  Layers r(reference, 3, 0.25f, true, 0);
  a.release(); r.release();
  e.mix(2048); reference.mix(2048);
  const Handle group = e.s.createVoiceGroup();
  e.s.addVoiceToGroup(group, b.voices[0]);
  const Handle gone = b.voices[2] + (1u << 12);  // Another play index.
  const auto reject = [&](const char *what, const std::vector<Handle> &out,
                          const std::vector<Handle> &in, double fade,
                          SoLoud::VoiceGroupHandoffResult want) {
    const auto before = state(e, {&a, &b});
    const auto got = handoff(e, out, in, fade);
    CHECK(got == want, "%s: result %d, want %d", what, got, want);
    CHECK(state(e, {&a, &b}) == before, "%s: a rejected call changed a voice", what);
    const Signal x = e.mix(512), y = reference.mix(512);
    CHECK(x == y, "%s: a rejected call changed the output", what);
  };
  const auto invalid = SoLoud::VOICE_GROUP_HANDOFF_INVALID_INPUT;
  const auto &A = a.voices, &B = b.voices;
  std::vector<Handle> many;
  for (unsigned i = 1; i <= 65; ++i) many.push_back((1u << 12) | i);
  reject("empty outgoing", {}, B, kFade, invalid);
  reject("empty incoming", A, {}, kFade, invalid);
  reject("65 outgoing", many, B, kFade, invalid);
  reject("65 incoming", A, many, kFade, invalid);
  reject("duplicate outgoing", {A[0], A[1], A[0]}, B, kFade, invalid);
  reject("duplicate incoming", A, {B[0], B[1], B[1]}, kFade, invalid);
  reject("overlap", A, {B[0], A[2]}, kFade, invalid);
  reject("group as incoming", A, {group}, kFade, invalid);
  reject("group as outgoing", {group}, B, kFade, invalid);
  reject("zero handle", A, {B[0], 0}, kFade, invalid);
  reject("negative fade", A, B, -0.001, invalid);
  reject("NaN fade", A, B, std::numeric_limits<double>::quiet_NaN(), invalid);
  reject("infinite fade", A, B, std::numeric_limits<double>::infinity(), invalid);
  CHECK(e.s.handoffVoiceGroups(nullptr, 1, B.data(), 3, kFade) == invalid &&
            e.s.handoffVoiceGroups(A.data(), 3, nullptr, 1, kFade) == invalid,
        "null lists");
  reject("every outgoing gone", {gone}, B, kFade,
         SoLoud::VOICE_GROUP_HANDOFF_OUTGOING_ENDED);
  reject("incoming gone", A, {B[0], B[1], gone}, kFade,
         SoLoud::VOICE_GROUP_HANDOFF_INCOMING_NOT_FOUND);
  // Silent, so that the output stays comparable: the last one is what is wrong.
  const auto notReady = SoLoud::VOICE_GROUP_HANDOFF_INCOMING_NOT_READY;
  for (unsigned kind = 0; kind < 6; ++kind) {
    Layers c(e, 1, 0.0f, false, 0);
    const Handle h = c.voices[0];
    const char *what = "";
    switch (kind) {
      case 0: what = "playing incoming"; e.s.setPause(h, false); break;
      case 1: what = "incoming fading to a pause"; e.s.setPause(h, false);
        e.mix(512); reference.mix(512); e.s.setPauseWithFade(h, true, 1.0);
        break;
      case 2: what = "incoming fading to a stop"; e.s.setPause(h, false);
        e.mix(512); reference.mix(512); e.s.stopWithFade(h, 1.0); break;
      case 3: what = "delayed incoming"; e.s.setDelaySamples(h, rate); break;
      case 4: what = "incoming with a scheduled stop"; e.s.scheduleStop(h, 5); break;
      case 5: what = "incoming with a scheduled pause"; e.s.schedulePause(h, 5); break;
    }
    const auto before = state(e, {&c});
    reject(what, A, {B[0], B[1], B[2], h}, kFade, notReady);
    // A playing voice goes on: only its ramp and flags are compared.
    const auto after = state(e, {&c});
    if (kind >= 3) CHECK(before == after, "%s: the voice changed", what);
    e.s.stop(h);
  }
  CHECK(handoff(e, A, B, kFade) == SoLoud::VOICE_GROUP_HANDOFF_SUCCESS,
        "the same voices must still hand off after the rejections");
  e.s.destroyVoiceGroup(group);

  SoLoud::Soloud off;
  const Handle one = (1u << 12) | 1, two = (1u << 12) | 2;
  CHECK(off.handoffVoiceGroups(&one, 1, &two, 1, kFade) ==
            SoLoud::VOICE_GROUP_HANDOFF_BACKEND_NOT_INITIALIZED, "no engine");
}

void endedOutgoing(unsigned rate) {
  Scene e(rate);
  Layers a(e, 3, 0.25f, false, 0), b(e, 3, 0.25f, false, 0);
  Layers ending(e, 1, 0.25f, false, 0, 600);
  ending.streams[0]->setDataIsEnded();
  a.release(); ending.release();
  e.mix(4096);
  CHECK(!e.s.isValidVoiceHandle(ending.voices[0]), "the short layer must end");
  CHECK(handoff(e, {ending.voices[0]}, b.voices, kFade) ==
            SoLoud::VOICE_GROUP_HANDOFF_OUTGOING_ENDED, "only ended voices");
  for (Handle h : b.voices) CHECK(e.paused(h), "rejected, but released");
  // A voice on its way to a stop is as good as gone, and still ends.
  e.s.stopWithFade(a.voices[2], kFade);
  CHECK(handoff(e, {a.voices[2]}, b.voices, kFade) ==
            SoLoud::VOICE_GROUP_HANDOFF_OUTGOING_ENDED, "only stopping voices");
  CHECK(handoff(e, {ending.voices[0], a.voices[0], a.voices[1], a.voices[2]},
                b.voices, kFade) == SoLoud::VOICE_GROUP_HANDOFF_SUCCESS,
        "ended layers beside live ones");
  e.mix(2048);
  CHECK(e.paused(a.voices[0]) && e.paused(a.voices[1]), "live layers must pause");
  CHECK(!e.s.isValidVoiceHandle(a.voices[2]), "the stopping layer must end");
  for (Handle h : b.voices) CHECK(!e.paused(h), "the new side must play");
  b.aligned("new layers");
}

// An already paused old side counts as present: it keeps its place and the new
// side starts. The caller decides whether that is what it wants.
void pausedOutgoing(unsigned rate) {
  const double level = steady(rate, 0.25f);
  for (unsigned kind = 0; kind < 3; ++kind)
    for (double fade : {0.0, kFade}) {
      Scene e(rate);
      Layers a(e, 3, 0.25f, false, 0), b(e, 3, 0.25f, false, 0);
      if (kind > 0) { a.release(); e.mix(4096); }
      if (kind == 1) for (Handle h : a.voices) e.s.setPause(h, true);
      if (kind == 2) {  // Still fading to its pause.
        const Handle g = e.s.createVoiceGroup();
        for (Handle h : a.voices) e.s.addVoiceToGroup(g, h);
        e.s.setPauseWithFade(g, true, 0.005);
        e.s.destroyVoiceGroup(g);
      }
      const uint64_t place = a.consumed();
      CHECK(handoff(e, a.voices, b.voices, fade) ==
                SoLoud::VOICE_GROUP_HANDOFF_SUCCESS, "paused old side %u", kind);
      const Signal x = e.mix(4096);
      CHECK(range(x).high <= level + 1e-5, "paused old side %u peaks at %.6f", kind,
            range(x).high);
      for (Handle h : a.voices) CHECK(e.paused(h), "kind %u resumed", kind);
      if (kind < 2) CHECK(a.consumed() == place, "kind %u moved", kind);
      a.aligned("paused old layers"); b.aligned("new layers");
      CHECK(std::fabs(x.back() - level) < 1e-5, "the new side must play");
    }
}

void zeroFade(unsigned rate) {
  const double level = steady(rate, 0.25f);
  Scene e(rate);
  Layers a(e, 3, 0.25f, false, 0), b(e, 3, -0.25f, false, 0);
  a.release(); e.mix(4096);
  // An earlier fade in that never ran must not outlive the switch.
  for (Handle h : b.voices) {
    e.s.fadeOutAndHold(h, 0); e.s.fadeIn(h, 1.0);
  }
  CHECK(handoff(e, a.voices, b.voices, 0) == SoLoud::VOICE_GROUP_HANDOFF_SUCCESS,
        "zero fade");
  for (Handle h : a.voices)
    CHECK(e.paused(h) && e.s.getFadeOutTimeLeft(h) == 0, "must pause at once");
  const Signal x = e.mix(2048);
  unsigned between = 0;
  for (float v : x) between += std::fabs(std::fabs(v) - level) > 1e-5;
  CHECK(between <= 4, "%u samples are neither the old nor the new level", between);
  CHECK(std::fabs(x.back() + level) < 1e-5, "the new side must play in full");

  // A device that does not run: the old side is paused now, the new one keeps
  // its fade in for the first block.
  CHECK(handoff(e, b.voices, a.voices, kFade, false) ==
            SoLoud::VOICE_GROUP_HANDOFF_SUCCESS, "without a running device");
  for (Handle h : b.voices) CHECK(e.paused(h), "must not wait for a mixer");
  const Signal y = e.mix(2048);
  CHECK(range(y).high <= level + 1e-5, "peak %.6f", range(y).high);
  a.aligned("released layers");
}

// With audio rendered ahead both sides change at the write head: what is
// already in the ring is heard first, then the switch, without a gap. Files
// can be rewound, so a plain pause of one is heard at the playhead; a stream
// cannot.
void renderedAhead(unsigned rate, bool file) {
  const double output = steady(rate, 0.25f);
  for (double fade : {0.0, kFade}) {
    Scene e(rate, true);
    // The ring is read before the final clip stage, which scales the output.
    const double level = output / e.s.getPostClipScaler();
    CHECK(e.s.isRenderAheadEnabled(), "the ring must be on");
    Layers a(e, 3, 0.25f, false, 0), b(e, 3, 0.25f, false, 0);
    SoLoud::Wav wav;
    std::vector<float> pcm(rate * 2, 0.25f);
    CHECK(wav.loadRawWave(pcm.data(), static_cast<unsigned>(pcm.size()),
                          static_cast<float>(rate), 1, true, false) == 0, "file");
    std::vector<Handle> out = a.voices, in = b.voices;
    if (file) out = {e.s.play(wav, 1, 0, true)}, in = {e.s.play(wav, 1, 0, true)};
    for (Handle h : out) e.s.setPause(h, false);
    Signal x(1024 * 2);
    for (unsigned i = 0; i < 8; ++i) {
      e.s.renderRingTopUp_internal();
      e.s.mRenderRing.read(x.data(), 1024);
    }
    e.s.renderRingTopUp_internal();
    CHECK(e.s.mRenderRing.availableToRead() > 1024, "nothing rendered ahead");
    CHECK(handoff(e, out, in, fade) == SoLoud::VOICE_GROUP_HANDOFF_SUCCESS,
          "handoff");
    unsigned low = 0;
    double high = 0;
    for (unsigned i = 0; i < 12; ++i) {
      e.s.mRenderRing.read(x.data(), 1024);
      for (float v : x) {
        low += std::fabs(v) < level * 0.98;
        high = std::max<double>(high, std::fabs(v));
      }
      e.s.renderRingTopUp_internal();
    }
    CHECK(low <= (fade > 0 ? 0u : 4u), "file %d, fade %.3f: %u low samples", file,
          fade, low);
    CHECK(high <= level + 1e-5, "file %d, fade %.3f: peak %.6f", file, fade, high);
    for (Handle h : out) CHECK(e.paused(h), "old side still plays");
    for (Handle h : in) CHECK(!e.paused(h), "new side does not play");
    a.aligned("old layers"); b.aligned("new layers");
    e.s.stopAll();
  }
}

// ---- The C export and the Player ------------------------------------------

unsigned stream(unsigned frames) {
  unsigned hash = 0;
  CHECK(setBufferStream(&hash, 8u << 20, 1, 0.1, 44100, 2, PCM_F32LE, nullptr,
                        nullptr) == noError, "set up a stream");
  const Signal pcm(frames * 2, 0.125f);
  CHECK(addAudioDataStream(hash,
            reinterpret_cast<const unsigned char *>(pcm.data()),
            static_cast<unsigned>(pcm.size() * sizeof(float))) == noError, "feed");
  return hash;
}
unsigned playPaused(unsigned hash) {
  unsigned handle = 0;
  CHECK(play(hash, 0, 1, 0, true, false, 0, -1, 0, 0, 1, &handle) == noError,
        "play paused");
  return handle;
}
bool userPaused(unsigned handle) {
  const ActiveSound *sound = player->findByHandle(handle);
  CHECK(sound != nullptr, "sound of a voice");
  if (sound != nullptr)
    for (const auto &voice : sound->handle)
      if (voice.handle == handle) return voice.isUserPaused;
  return false;
}

void exported() {
  unsigned out = 1, in = 2;
  CHECK(handoffVoiceGroups(&out, 1, &in, 1, kFade) == backendNotInited,
        "no engine");
  CHECK(initEngine(-1, 44100, 2048, 2, 1, 0, 0) == noError, "engine");
  // The device's thread must not mix beside the test.
  CHECK(stopAudioDevice(1) == noError &&
            getAudioDeviceState() == audioDeviceStopped, "stop the device");
  const unsigned oldHash = stream(512), newHash = stream(44100);
  out = playPaused(oldHash); in = playPaused(newHash);
  CHECK(setPause(out, false) == noError, "start the old voice");
  CHECK(stopAudioDevice(1) == noError, "stop the device again");
  CHECK(!userPaused(out) && userPaused(in), "pause flags before");

  CHECK(handoffVoiceGroups(nullptr, 1, &in, 1, kFade) == nullPointer &&
            handoffVoiceGroups(&out, 1, nullptr, 1, kFade) == nullPointer, "null");
  CHECK(handoffVoiceGroups(&out, 0, &in, 1, kFade) == invalidParameter &&
            handoffVoiceGroups(&out, 1, &in, -1, kFade) == invalidParameter,
        "counts");
  CHECK(handoffVoiceGroups(&out, 1, &out, 1, kFade) == invalidParameter, "overlap");
  CHECK(handoffVoiceGroups(&in, 1, &out, 1, kFade) == invalidParameter,
        "playing incoming");
  CHECK(handoffVoiceGroups(&out, 1, &in, 1, -1) == invalidParameter, "fade");
  const unsigned gone = in + (1u << 12);
  CHECK(handoffVoiceGroups(&out, 1, &gone, 1, kFade) == soundHandleNotFound &&
            handoffVoiceGroups(&gone, 1, &in, 1, kFade) == soundHandleNotFound,
        "missing voices");
  CHECK(!userPaused(out) && userPaused(in) && !player->soloud.getPause(out) &&
            player->soloud.getPause(in), "a rejected call changed a voice");

  CHECK(getAudioDeviceState() != audioDeviceStarted, "the device must not run");
  CHECK(handoffVoiceGroups(&out, 1, &in, 1, kFade) == noError, "handoff");
  CHECK(userPaused(out) && !userPaused(in), "pause flags after");
  CHECK(player->soloud.getPause(out) && !player->soloud.getPause(in), "pauses");
  CHECK(player->soloud.getFadeOutTimeLeft(out) == 0,
        "without a device the old side must be paused at once");
  // More data must not start a voice that was handed off.
  const Signal more(44100 * 2, 0.125f);
  CHECK(addAudioDataStream(oldHash,
            reinterpret_cast<const unsigned char *>(more.data()),
            static_cast<unsigned>(more.size() * sizeof(float))) == noError,
        "refill the old stream");
  CHECK(player->soloud.getPause(out) && userPaused(out),
        "a delivery resumed the old side");
  dispose();
  CHECK(handoffVoiceGroups(&out, 1, &in, 1, kFade) == backendNotInited,
        "after dispose");
}
}  // namespace

int main(int argc, char **argv) {
  ctest::parseArgs(argc, argv);
  for (unsigned rate : {44100u, 48000u}) {
    if (ctest::selected("refill")) for (unsigned n : {1u, 3u}) refillBoundary(rate, n);
    if (ctest::selected("tone")) for (unsigned n : {1u, 3u}) continuesTone(rate, n);
    if (ctest::selected("silent_main")) silentMain(rate);
    if (ctest::selected("rejects")) rejects(rate);
    if (ctest::selected("ended")) endedOutgoing(rate);
    if (ctest::selected("paused")) pausedOutgoing(rate);
    if (ctest::selected("zero_fade")) zeroFade(rate);
    if (ctest::selected("rendered_ahead"))
      for (bool file : {false, true}) renderedAhead(rate, file);
  }
  if (ctest::selected("export")) exported();
  return ctest::summary("voice_group_handoff_test");
}
