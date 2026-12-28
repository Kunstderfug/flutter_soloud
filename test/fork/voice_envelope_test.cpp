// The voice envelope (soloud_fork_voice_envelope.h): clip gain, fades and
// loop-boundary ramps, sample by sample on the mixer's output, then through
// the C exports. Each render is compared with the same render without an
// envelope, multiplied by gains this file works out on its own. Null backends
// only: no audio hardware, assets or sleeping.
#include "bindings.h"
#include "player.h"
#include "soloud.h"
#include "soloud_wav.h"
#include "soloud_wavstream.h"
#include "../support/c_tests_checks.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" std::unique_ptr<Player> &player;

namespace {
using Handle = SoLoud::handle;
using Voice = SoLoud::AudioSourceInstance;
using Env = SoLoud::VoiceEnvelope;
using Signal = std::vector<float>;
constexpr int kNone = SoLoud::VOICE_FADE_NONE;
constexpr int kLinear = SoLoud::VOICE_FADE_LINEAR;
constexpr int kPower = SoLoud::VOICE_FADE_EQUAL_POWER;
constexpr double kHalfPi = 1.57079632679489661923;
constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
#ifdef __FAST_MATH__
// The resampler itself then rounds by where a block ends; 4x makes it more.
constexpr double kEps = 2.5e-7;
#else
constexpr double kEps = 3e-8;  // Half a float step at the levels used here.
#endif

Env gainOnly(float gain) { Env e; e.mClipGain = gain; return e; }
Env fadeIn(int64_t start, int64_t length, int curve) {
  Env e; e.mFadeInStart = start; e.mFadeInLength = length; e.mFadeInCurve = curve;
  return e;
}
Env fadeOut(int64_t start, int64_t length, int curve) {
  Env e; e.mFadeOutStart = start; e.mFadeOutLength = length; e.mFadeOutCurve = curve;
  return e;
}

// The formula, written as StudioEdgeFades writes it: max(0, n - start) /
// length going in, max(0, end - n) / length going out, at most 1.
double shape(double t, int curve) {
  t = std::min(1.0, std::max(0.0, t));
  return curve == kPower ? std::sin(t * kHalfPi) : t;
}
double expectedGain(const Env &e, int64_t n) {
  double g = e.mClipGain;
  const double x = static_cast<double>(n);
  if (e.mFadeInLength > 0 && e.mFadeInCurve != kNone)
    g *= shape((x - e.mFadeInStart) / e.mFadeInLength, e.mFadeInCurve);
  // cos(t) of the way out is sin(1 - t).
  if (e.mFadeOutLength > 0 && e.mFadeOutCurve != kNone)
    g *= shape((static_cast<double>(e.mFadeOutStart) + e.mFadeOutLength - x) /
                   e.mFadeOutLength, e.mFadeOutCurve);
  if (e.mBoundaryInLength > 0) g *= shape(x / e.mBoundaryInLength, kLinear);
  if (e.mBoundaryOutLength > 0 && e.mBoundaryOutStart >= 0)
    g *= shape((static_cast<double>(e.mBoundaryOutStart) + e.mBoundaryOutLength - x) /
                   e.mBoundaryOutLength, kLinear);
  return g;
}

// ---- A mixer and its sources -----------------------------------------------

// Never silent, never repeating within a test, at most 0.2: 4x stays under 1.
Signal tone(unsigned frames, unsigned channels) {
  Signal pcm(frames * channels);
  uint32_t seed = 12345;
  for (float &v : pcm) {
    seed = seed * 1664525u + 1013904223u;
    v = 0.1f + 0.1f * static_cast<float>(seed >> 8) / 16777216.0f;
  }
  return pcm;
}

struct Scene {
  SoLoud::Soloud s;
  std::vector<SoLoud::AudioSource *> sources;
  explicit Scene(unsigned resampler = SoLoud::Soloud::RESAMPLER_LINEAR,
                 bool ring = false) {
    if (ring) s.setRenderAheadConfig(512, 4096);
    CHECK(s.init(0, SoLoud::Soloud::NULLDRIVER, 48000, 512, 2) ==
              SoLoud::SO_NO_ERROR, "null engine init");
    s.setMainResampler(resampler);
    s.setPostClipScaler(1);
  }
  ~Scene() {
    s.stopAll();
    s.deinit();
    // The sources live on, for the next engine.
    for (SoLoud::AudioSource *source : sources) source->mSoloud = nullptr;
  }

  Handle prepare(SoLoud::AudioSource &source) {
    sources.push_back(&source);
    const Handle h = s.play(source, 1, 0, true);
    s.setPanAbsolute(h, 1, 1);
    // Reach the pan now, not over the first buffer.
    Voice *v = voice(h);
    for (float &c : v->mCurrentChannelVolume) c = 1;
    return h;
  }
  Signal mix(unsigned frames, unsigned block = 128) {
    Signal out(frames * 2);
    for (unsigned i = 0; i < frames; i += block)
      s.mix(out.data() + i * 2, std::min(frames - i, block));
    return out;
  }
  Voice *voice(Handle h) {
    const int slot = s.getVoiceFromHandle_internal(h);
    return slot < 0 ? nullptr : s.mVoice[slot];
  }
  void set(Handle h, const Env &e) {
    CHECK(s.setVoiceEnvelope(h, &e) == SoLoud::SO_NO_ERROR, "set an envelope");
  }
};

void load(SoLoud::Wav &wav, unsigned frames, unsigned channels, float rate = 48000) {
  Signal pcm = tone(frames, channels);
  CHECK(wav.loadRawWave(pcm.data(), static_cast<unsigned>(pcm.size()), rate,
                        channels, true, false) == 0, "load");
}

// `got` is `plain` with gain(first + i) on frame i.
void compare(const char *what, const Signal &got, const Signal &plain,
             const std::function<double(int64_t)> &gain, int64_t first = 0) {
  CHECK(got.size() == plain.size(), "%s: sizes", what);
  double worst = 0;
  size_t at = 0;
  for (size_t i = 0; i < got.size(); ++i) {
    const double want = plain[i] * gain(first + static_cast<int64_t>(i / 2));
    const double off = std::fabs(got[i] - want);
    if (!(off <= worst)) worst = off, at = i / 2;
  }
  CHECK(worst <= kEps, "%s: frame %zu is off by %g", what, at, worst);
}
void compare(const char *what, const Signal &got, const Signal &plain, const Env &e,
             int64_t first = 0) {
  compare(what, got, plain, [&](int64_t n) { return expectedGain(e, n); }, first);
}

// ---- The formula -------------------------------------------------------------

void formula() {
  CHECK(Env().isValid() && Env().gainAt(0) == 1 && Env().gainAt(kMax) == 1,
        "an unset envelope does nothing");
  const Env in = fadeIn(0, 4, kLinear), out = fadeOut(10, 4, kLinear);
  const double up[] = {0, 0.25, 0.5, 0.75, 1, 1}, down[] = {1, 0.75, 0.5, 0.25, 0, 0};
  for (int n = 0; n < 6; ++n)
    CHECK(in.gainAt(n) == up[n] && out.gainAt(10 + n) == down[n], "edge %d", n);
  CHECK(in.gainAt(-5) == 0 && out.gainAt(9) == 1, "outside");
  CHECK(std::fabs(fadeIn(0, 4, kPower).gainAt(2) - std::sqrt(0.5)) < 1e-15 &&
            std::fabs(fadeOut(0, 4, kPower).gainAt(2) - std::sqrt(0.5)) < 1e-15,
        "equal power halfway");
  for (int64_t length : {1, 2, 3, 480, 4801}) {
    const Env a = fadeIn(100, length, kPower), b = fadeOut(100, length, kPower);
    double worst = 0;
    for (int64_t n = 90; n < 110 + length; ++n)
      worst = std::max(worst, std::fabs(a.gainAt(n) * a.gainAt(n) +
                                        b.gainAt(n) * b.gainAt(n) - 1));
    CHECK(worst < 1e-12, "power of a %d frame crossfade is off by %g",
          static_cast<int>(length), worst);
  }
  // Starts and lengths no int64_t difference can hold.
  CHECK(fadeIn(kMin, kMax, kLinear).gainAt(kMax) == 1 &&
            fadeOut(kMin, kMax, kLinear).gainAt(kMax) == 0 &&
            fadeIn(kMax, 1, kLinear).gainAt(0) == 0 &&
            std::fabs(fadeIn(kMin, kMax, kLinear).gainAt(kMin / 2) - 0.5) < 1e-12,
        "extreme numbers");
  // A part with no length or no curve is off, also past its end.
  CHECK(fadeOut(0, 0, kLinear).gainAt(9) == 1 && fadeOut(0, 5, kNone).gainAt(9) == 1 &&
            fadeIn(50, 0, kPower).gainAt(9) == 1, "parts that are off");
  Env e;
  e.mBoundaryOutLength = 5;
  CHECK(e.gainAt(100) == 1, "a boundary out before 0 is off");
  // isConstant() must never claim a flat range that is not.
  Env all = fadeIn(-3, 9, kPower);
  all.mFadeOutStart = 12; all.mFadeOutLength = 7; all.mFadeOutCurve = kPower;
  all.mBoundaryInLength = 4; all.mBoundaryOutStart = 15; all.mBoundaryOutLength = 2;
  for (int64_t a = -6; a < 26; ++a)
    for (int64_t b = a; b < 26; ++b) {
      bool flat = true;
      for (int64_t n = a; n <= b; ++n) flat = flat && all.gainAt(n) == all.gainAt(a);
      CHECK(flat || !all.isConstant(a, b), "[%d, %d] is not flat",
            static_cast<int>(a), static_cast<int>(b));
    }
  CHECK(all.isConstant(6, 12) && all.isConstant(19, 25), "flat ranges");
}

// ---- The mixer ---------------------------------------------------------------

std::vector<Env> envelopes() {
  std::vector<Env> all;
  for (float gain : {0.0f, 0.5f, 1.0f, 2.5f, 4.0f}) all.push_back(gainOnly(gain));
  for (int curve : {kLinear, kPower}) {
    all.push_back(fadeIn(0, 777, curve));
    all.push_back(fadeIn(300, 1, curve));
    all.push_back(fadeIn(-400, 1000, curve));  // A seek into the fade.
    all.push_back(fadeIn(-400, 400, curve));   // And right to its end.
    all.push_back(fadeOut(500, 1001, curve));
    all.push_back(fadeOut(-250, 900, curve));
    Env e = fadeIn(-100, 1500, curve);  // Everything at once.
    e.mClipGain = 2.5f;
    e.mFadeOutStart = 600; e.mFadeOutLength = 1300; e.mFadeOutCurve = kPower;
    e.mBoundaryInLength = 240;
    e.mBoundaryOutStart = 1500; e.mBoundaryOutLength = 240;
    all.push_back(e);
  }
  return all;
}

void mixer() {
  const std::vector<Env> all = envelopes();
  for (unsigned resampler : {SoLoud::Soloud::RESAMPLER_LINEAR,
                             SoLoud::Soloud::RESAMPLER_CATMULLROM})
    for (unsigned channels : {1u, 2u})
      for (float rate : {48000.0f, 44100.0f}) {
        SoLoud::Wav wav;
        load(wav, 6000, channels, rate);
        Scene plainScene(resampler);
        plainScene.s.setPause(plainScene.prepare(wav), false);
        const Signal plain = plainScene.mix(2200);
        for (size_t i = 0; i < all.size(); ++i)
          // The result must not depend on the size of the blocks.
          for (unsigned block : {37u, 512u, 2200u}) {
            Scene e(resampler);
            const Handle h = e.prepare(wav);
            e.set(h, all[i]);
            e.s.setPause(h, false);
            char what[96];
            snprintf(what, sizeof what, "envelope %zu, %u ch, %.0f Hz, blocks of %u",
                     i, channels, rate, block);
            compare(what, e.mix(2200, block), plain, all[i]);
            CHECK(e.voice(h) && e.voice(h)->mEnvelopeSample == 2200, "%s: clock", what);
          }
      }
}

// Two voices of one file on disk, each with its own side of a crossfade.
void sharedFile() {
  std::vector<unsigned char> file(44 + 8000 * 2);
  const auto put = [&](size_t at, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) file[at + i] = v >> (8 * i);
  };
  memcpy(&file[0], "RIFF", 4); put(4, file.size() - 8, 4);
  memcpy(&file[8], "WAVEfmt ", 8); put(16, 16, 4); put(20, 1, 2); put(22, 1, 2);
  put(24, 48000, 4); put(28, 96000, 4); put(32, 2, 2); put(34, 16, 2);
  memcpy(&file[36], "data", 4); put(40, 16000, 4);
  for (unsigned i = 0; i < 8000; ++i) put(44 + i * 2, 6000 + i % 500, 2);
  const char *tmp = getenv("TMPDIR");
  const std::string path =
      std::string(tmp && tmp[0] ? tmp : "/tmp") +
      "/soloud_voice_envelope_shared_" + std::to_string(getpid()) + ".wav";
  FILE *f = fopen(path.c_str(), "wb");
  CHECK(f != nullptr, "create disk wav");
  CHECK(fwrite(file.data(), 1, file.size(), f) == file.size(), "write disk wav");
  CHECK(fclose(f) == 0, "close disk wav");

  SoLoud::WavStream stream;
  const SoLoud::result loaded = stream.load(path.c_str());
  CHECK(loaded == 0, "open the file from disk");
  const Env in = fadeIn(200, 960, kPower), out = fadeOut(200, 960, kPower);
  Scene one, both;
  one.s.setPause(one.prepare(stream), false);
  const Signal plain = one.mix(3000);
  const Handle a = both.prepare(stream), b = both.prepare(stream);
  both.set(a, in); both.set(b, out);
  both.s.setPause(a, false); both.s.setPause(b, false);
  compare("shared file on disk", both.mix(3000), plain, [&](int64_t n) {
    return expectedGain(in, n) + expectedGain(out, n);
  });
  stream.stop();
  remove(path.c_str());
}

void pauseAndStart() {
  SoLoud::Wav wav;
  load(wav, 9000, 2);
  Env env = fadeIn(-50, 1500, kPower);
  env.mFadeOutStart = 1600; env.mFadeOutLength = 500; env.mFadeOutCurve = kLinear;
  Scene p;
  const Handle ph = p.prepare(wav);
  p.s.setPause(ph, false);
  const Signal plain = p.mix(3000);

  Scene e;
  const Handle h = e.prepare(wav);
  e.set(h, env);
  e.mix(1000);  // Prepared, not started: the clock must not run.
  CHECK(e.voice(h)->mEnvelopeSample == 0, "the clock ran before the start");
  e.s.setPause(h, false);
  Signal got = e.mix(701, 100);
  e.s.setPause(h, true);
  const Signal silent = e.mix(5000);
  CHECK(std::all_of(silent.begin(), silent.end(), [](float v) { return v == 0; }),
        "a paused voice sounds");
  CHECK(e.voice(h)->mEnvelopeSample == 701, "the clock ran while paused");
  e.s.setPause(h, false);
  const Signal rest = e.mix(3000 - 701, 100);
  got.insert(got.end(), rest.begin(), rest.end());
  compare("pause and resume", got, plain, env);

  // A start in the middle of a block, some blocks later.
  Scene d;
  const Handle dh = d.prepare(wav);
  d.set(dh, env);
  d.s.setDelaySamples(dh, 1234);
  d.s.setPause(dh, false);
  const Signal late = d.mix(1234 + 3000);
  CHECK(std::all_of(late.begin(), late.begin() + 2468, [](float v) { return v == 0; }),
        "sound before the start");
  compare("scheduled start", Signal(late.begin() + 2468, late.end()), plain, env);

  // The same with an engine time, set after the call that schedules it.
  Scene c;
  const Handle ch = c.s.playScheduled(1000.0 / 48000, wav);
  c.s.setPanAbsolute(ch, 1, 1);
  for (float &v : c.voice(ch)->mCurrentChannelVolume) v = 1;
  c.set(ch, env);
  const Signal clocked = c.mix(4000);
  compare("engine time", Signal(clocked.begin() + 2000, clocked.end()), plain, env);
}

void liveChanges() {
  SoLoud::Wav wav;
  load(wav, 9000, 1);
  Scene p;
  p.s.setPause(p.prepare(wav), false);
  const Signal plain = p.mix(3000);

  Scene e;
  const Handle h = e.prepare(wav);
  const Env first = fadeIn(0, 2000, kLinear);
  e.set(h, first);
  e.s.setPause(h, false);
  compare("before a change", e.mix(512), Signal(plain.begin(), plain.begin() + 1024),
          first);
  const auto part = [&](unsigned from, unsigned to) {
    return Signal(plain.begin() + from * 2, plain.begin() + to * 2);
  };
  // A gain of 0 keeps the voice alive, and it comes back where it should.
  Env zero = first; zero.mClipGain = 0;
  e.set(h, zero);
  compare("gain 0", e.mix(512), part(512, 1024), zero, 512);
  CHECK(e.s.isValidVoiceHandle(h), "gain 0 ended the voice");
  Env loud = first; loud.mClipGain = 4;
  e.set(h, loud);
  compare("raised again", e.mix(512), part(1024, 1536), loud, 1024);
  // A refused envelope changes nothing.
  Env bad = first; bad.mFadeInLength = -1;
  CHECK(e.s.setVoiceEnvelope(h, &bad) == SoLoud::INVALID_PARAMETER, "bad length");
  compare("after a refusal", e.mix(512), part(1536, 2048), loud, 1536);
  CHECK(e.s.setVoiceEnvelope(h, nullptr) == SoLoud::SO_NO_ERROR, "clear");
  compare("cleared", e.mix(512), part(2048, 2560), Env(), 2048);
  // The clock went on, so an envelope set now is still counted from the start.
  const Env end = fadeOut(2500, 300, kPower);
  e.set(h, end);
  compare("set late", e.mix(440), part(2560, 3000), end, 2560);
}

// A voice that is virtual but ticking keeps its place in the envelope.
void inaudible() {
  SoLoud::Wav wav;
  load(wav, 9000, 1);
  const Env env = fadeIn(0, 2500, kLinear);
  Scene p, e;
  p.s.setPause(p.prepare(wav), false);
  const Signal plain = p.mix(2048);
  const Handle h = e.prepare(wav);
  e.set(h, env);
  e.s.setInaudibleBehavior(h, true, false);
  e.s.setPause(h, false);
  // Only the 3d code sets this flag. The volume is not what is tested.
  e.voice(h)->mFlags |= Voice::INAUDIBLE;
  e.mix(1024, 100);
  CHECK(e.voice(h)->mEnvelopeSample == 1024, "the clock stopped unheard");
  e.voice(h)->mFlags &= ~Voice::INAUDIBLE;
  e.mix(512);
  compare("heard again", e.mix(512), Signal(plain.begin() + 3072, plain.end()), env, 1536);
}

// The next voice in the slot, or of the source, starts clean.
void reuse() {
  SoLoud::Wav wav;
  load(wav, 4000, 1);
  Scene p, e;
  p.s.setPause(p.prepare(wav), false);
  const Signal plain = p.mix(1000);
  for (int i = 0; i < 3; ++i) {
    const Handle h = e.prepare(wav);
    e.s.setPause(h, false);
    compare("a new voice", e.mix(1000), plain, Env());
    e.set(h, gainOnly(0));
    const int slot = e.s.getVoiceFromHandle_internal(h);
    e.s.stop(h);
    e.mix(64);
    CHECK(e.s.setVoiceEnvelope(h, nullptr) == SoLoud::FILE_NOT_FOUND, "stopped voice");
    const Handle next = e.prepare(wav);
    CHECK(e.s.getVoiceFromHandle_internal(next) == slot, "the slot must be reused");
    CHECK(!e.voice(next)->mHasEnvelope && e.voice(next)->mEnvelopeSample == 0, "stale");
    e.s.stop(next);
    e.mix(64);
  }
}

// Audio rendered ahead and mixed again after a rollback has the same envelope.
void rollback() {
  SoLoud::Wav wav;
  load(wav, 40000, 1);
  const Env env = fadeIn(0, 9000, kLinear);
  const auto run = [&](bool envelope, bool change, Signal &heard) {
    Scene e(SoLoud::Soloud::RESAMPLER_LINEAR, true);
    CHECK(e.s.isRenderAheadEnabled(), "the ring must be on");
    const Handle h = e.prepare(wav);
    if (envelope) e.set(h, env);
    e.s.setPause(h, false);
    Signal x(512 * 2);
    int64_t back = 0;
    for (int i = 0; i < 14; ++i) {
      e.s.renderRingTopUp_internal();
      e.s.mRenderRing.read(x.data(), 512);
      heard.insert(heard.end(), x.begin(), x.end());
      if (change && i % 3 == 1) {
        const int64_t before = e.voice(h)->mEnvelopeSample;
        e.s.setPause(h, true);  // Heard at the playhead: rolls back.
        back = std::max(back, before - e.voice(h)->mEnvelopeSample);
        e.s.setPause(h, false);
      }
    }
    return back;
  };
  Signal plain, straight;
  run(false, false, plain);
  run(true, false, straight);
  compare("rendered ahead", straight, plain, env);
  Signal plainBack, changed;
  run(false, true, plainBack);
  CHECK(run(true, true, changed) > 0, "nothing was rolled back");
  // The voice's own clock: how much of the source each frame is into it.
  size_t next = 0, matched = 0;
  double worst = 0;
  for (size_t i = 0; i < plainBack.size(); i += 2) {
    if (plainBack[i] == 0) continue;
    while (next < plain.size() && plain[next] != plainBack[i]) next += 2;
    if (next >= plain.size()) {
      CHECK(false, "frame %zu is not in the plain render", i / 2);
      return;
    }
    worst = std::max(worst, static_cast<double>(std::fabs(changed[i] - straight[next])));
    next += 2;
    ++matched;
  }
  CHECK(matched > 3000 && worst <= kEps, "after a rollback: %zu frames, off by %g",
        matched, worst);
}

void rejects() {
  SoLoud::Wav wav;
  load(wav, 4000, 1);
  Scene e;
  const Handle h = e.prepare(wav), group = e.s.createVoiceGroup();
  e.s.addVoiceToGroup(group, h);
  const float inf = std::numeric_limits<float>::infinity();
  std::vector<Env> bad;
  for (float g : {-1.0f, -1e-30f, inf, -inf, std::nanf(""), -std::nanf("")})
    bad.push_back(gainOnly(g));
  for (int64_t length : {int64_t{-1}, kMin}) {
    bad.push_back(fadeIn(0, length, kLinear));
    bad.push_back(fadeOut(0, length, kLinear));
    Env b; b.mBoundaryInLength = length; bad.push_back(b);
    Env c; c.mBoundaryOutLength = length; bad.push_back(c);
  }
  for (int curve : {-1, 3, 1 << 30}) {
    bad.push_back(fadeIn(0, 10, curve));
    bad.push_back(fadeOut(0, 10, curve));
  }
  for (size_t i = 0; i < bad.size(); ++i)
    CHECK(!bad[i].isValid() &&
              e.s.setVoiceEnvelope(h, &bad[i]) == SoLoud::INVALID_PARAMETER &&
              !e.voice(h)->mHasEnvelope, "bad envelope %zu", i);
  CHECK(gainOnly(-0.0f).isValid() && gainOnly(3e38f).isValid(), "good gains");
  const Env ok = gainOnly(1);
  CHECK(e.s.setVoiceEnvelope(group, &ok) == SoLoud::INVALID_PARAMETER &&
            e.s.setVoiceEnvelope(group, nullptr) == SoLoud::INVALID_PARAMETER, "a group");
  CHECK(e.s.setVoiceEnvelope(h + (1u << 12), &ok) == SoLoud::FILE_NOT_FOUND &&
            e.s.setVoiceEnvelope(0, &ok) == SoLoud::FILE_NOT_FOUND, "no such voice");
}

// One thread mixes, another changes the envelope. For --tsan.
void threads() {
  SoLoud::Wav wav;
  load(wav, 48000, 1);
  wav.setLooping(true);
  Scene e;
  const Handle h = e.prepare(wav);
  e.s.setPause(h, false);
  std::atomic<bool> done{false};
  std::thread changer([&] {
    for (int i = 0; !done; ++i) {
      const Env env = i % 2 ? fadeIn(0, 1000 + i % 7, kPower) : gainOnly(0.5f);
      e.s.setVoiceEnvelope(h, i % 5 ? &env : nullptr);
      std::this_thread::yield();
    }
  });
  const Signal out = e.mix(200000, 256);
  done = true;
  changer.join();
  // At most the source's own level: never a half-written envelope.
  CHECK(std::all_of(out.begin(), out.end(),
                    [](float v) { return v >= 0 && v <= 0.2001f; }), "torn envelope");
  CHECK(e.voice(h)->mEnvelopeSample == 200000, "clock");
}

// ---- The C exports -----------------------------------------------------------

PlayerErrors set(unsigned h, float gain, int64_t inLength = 0, int curve = 1) {
  return setVoiceEnvelope(h, gain, -5, inLength, curve, 7, 8, 2, 9, 10, 11);
}

void exported() {
  CHECK(set(1, 1) == backendNotInited && clearVoiceEnvelope(1) == backendNotInited,
        "no engine");
  CHECK(initEngine(-1, 44100, 2048, 2, 1, 0, 0) == noError, "engine");
  CHECK(stopAudioDevice(1) == noError, "stop the device");
  unsigned hash = 0, h = 0;
  CHECK(setBufferStream(&hash, 8u << 20, 1, 0.1, 44100, 2, PCM_F32LE, nullptr,
                        nullptr) == noError, "set up a stream");
  const Signal pcm = tone(4096, 2);
  CHECK(addAudioDataStream(hash, reinterpret_cast<const unsigned char *>(pcm.data()),
            static_cast<unsigned>(pcm.size() * sizeof(float))) == noError, "feed");
  CHECK(play(hash, 0, 1, 0, true, false, 0, -1, 0, 0, 1, &h) == noError, "play");
  const auto voice = [&] {
    return player->soloud.mVoice[player->soloud.getVoiceFromHandle_internal(h)];
  };
  CHECK(set(h, 2.5f, 6) == noError, "set");
  const Env &e = voice()->mEnvelope;
  CHECK(voice()->mHasEnvelope && e.mClipGain == 2.5f && e.mFadeInStart == -5 &&
            e.mFadeInLength == 6 && e.mFadeInCurve == 1 && e.mFadeOutStart == 7 &&
            e.mFadeOutLength == 8 && e.mFadeOutCurve == 2 && e.mBoundaryInLength == 9 &&
            e.mBoundaryOutStart == 10 && e.mBoundaryOutLength == 11, "every argument");
  CHECK(set(h, -1) == invalidParameter && set(h, std::nanf("")) == invalidParameter &&
            set(h, 1, -1) == invalidParameter && set(h, 1, 1, 3) == invalidParameter,
        "bad arguments");
  CHECK(e.mClipGain == 2.5f && e.mFadeInLength == 6, "a refusal changed the envelope");
  CHECK(set(h + (1u << 12), 1) == soundHandleNotFound &&
            clearVoiceEnvelope(h + (1u << 12)) == soundHandleNotFound, "no such voice");
  const unsigned group = createVoiceGroup();
  CHECK(set(group, 1) == invalidParameter &&
            clearVoiceEnvelope(group) == invalidParameter, "a group");
  CHECK(clearVoiceEnvelope(h) == noError && !voice()->mHasEnvelope &&
            clearVoiceEnvelope(h) == noError, "clear, twice");
  dispose();
  CHECK(set(h, 1) == backendNotInited, "after dispose");
}
}  // namespace

int main(int argc, char **argv) {
  ctest::parseArgs(argc, argv);
  if (ctest::selected("formula")) formula();
  if (ctest::selected("mixer")) mixer();
  if (ctest::selected("shared_file")) sharedFile();
  if (ctest::selected("pause_and_start")) pauseAndStart();
  if (ctest::selected("live_changes")) liveChanges();
  if (ctest::selected("inaudible")) inaudible();
  if (ctest::selected("reuse")) reuse();
  if (ctest::selected("rollback")) rollback();
  if (ctest::selected("rejects")) rejects();
  if (ctest::selected("threads")) threads();
  if (ctest::selected("export")) exported();
  return ctest::summary("voice_envelope_test");
}
