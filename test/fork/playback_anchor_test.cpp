// Standalone tests for Soloud::getPlaybackAnchors (the fork's exact
// played-position reading, soloud_core_playback_anchor.cpp), the bus-aware
// delays of scheduleVoiceGroupStartAt and the loop/seek cursor fixes they
// rely on.
//
// Every voice plays a ramp: source frame i has the value (i + 1) * 2^-20, so
// an output sample says exactly which frames the resampler read. The oracle
// takes one anchor, predicts every later output from it (the interpolation
// the mixer applies included) and compares the mix with that prediction.
//
// Build and run from the flutter_soloud repository root with:
//
//   ./test/fork/run_playback_anchor_test.sh

#include "soloud.h"
#include "soloud_audiosource.h"
#include "soloud_bus.h"
#include "soloud_filter.h"
#include "soloud_wav.h"
#include "native_audio_decoder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

// The OS decoder fallback of Wav, not used here (every sound is raw PCM).
DecodedAudioData NativeAudioDecoder::decodeFile(const char *)
{
    DecodedAudioData r;
    r.errorMessage = "stubbed in playback_anchor_test";
    return r;
}
DecodedAudioData NativeAudioDecoder::decodeMemory(const unsigned char *, size_t)
{
    DecodedAudioData r;
    r.errorMessage = "stubbed in playback_anchor_test";
    return r;
}

namespace {

using SoLoud::handle;
using SoLoud::Soloud;

constexpr unsigned int kRate = 48000;
constexpr long long kMul = 1LL << 20; // FIXPOINT_FRAC_MUL in soloud.cpp
constexpr double kRamp = 1.0 / 1048576.0;
constexpr unsigned int kRender = 3000;

int gFailures = 0;
int gAssertions = 0;
int gCases = 0;

#define EXPECT(condition, format, ...) do { \
    ++gAssertions; \
    if (!(condition)) { \
        ++gFailures; \
        std::fprintf(stderr, "  FAIL [%s:%d] " format "\n", \
                     __FILE__, __LINE__, ##__VA_ARGS__); \
    } \
} while (0)

const char *stateName(int aState)
{
    switch (aState)
    {
    case SoLoud::PLAYBACK_ANCHOR_OK: return "ok";
    case SoLoud::PLAYBACK_ANCHOR_DELAYED: return "delayed";
    case SoLoud::PLAYBACK_ANCHOR_PAUSED: return "paused";
    case SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING: return "notPlaying";
    case SoLoud::PLAYBACK_ANCHOR_NOT_FOUND: return "notFound";
    case SoLoud::PLAYBACK_ANCHOR_RENDER_AHEAD: return "renderAhead";
    case SoLoud::PLAYBACK_ANCHOR_INEXACT: return "inexact";
    case SoLoud::PLAYBACK_ANCHOR_UNSUPPORTED: return "unsupported";
    default: return "?";
    }
}

const char *resamplerName(unsigned int aResampler)
{
    switch (aResampler)
    {
    case Soloud::RESAMPLER_POINT: return "point";
    case Soloud::RESAMPLER_CATMULLROM: return "catmullrom";
    default: return "linear";
    }
}

// ---- Sources ------------------------------------------------------------------

// Exact in float for every frame below 2^24.
float rampValue(long long aFrame)
{
    return (float)((double)(aFrame + 1) * kRamp);
}

// A ramp without a read cursor (AudioSourceInstance::fork_getSourceCursor
// keeps its default).
class RampInstance final : public SoLoud::AudioSourceInstance {
public:
    unsigned int getAudio(float *aBuffer, unsigned int aSamplesToRead,
                          unsigned int /*aBufferSize*/) override
    {
        for (unsigned int i = 0; i < aSamplesToRead; i++)
            aBuffer[i] = rampValue(mNext + i);
        mNext += aSamplesToRead;
        return aSamplesToRead;
    }
    bool hasEnded() override { return false; }
    long long mNext = 0;
};

class RampSource final : public SoLoud::AudioSource {
public:
    explicit RampSource(float aRate)
    {
        mBaseSamplerate = aRate;
        mChannels = 1;
    }
    SoLoud::AudioSourceInstance *createInstance() override
    {
        return new RampInstance();
    }
};

// A source whose seek runs out of memory, like a pull stream that rebuilds
// its decoder under the audio mutex.
class ThrowingSeekInstance final : public SoLoud::AudioSourceInstance {
public:
    unsigned int getAudio(float *aBuffer, unsigned int aSamplesToRead,
                          unsigned int /*aBufferSize*/) override
    {
        std::fill(aBuffer, aBuffer + aSamplesToRead, 0.0f);
        return aSamplesToRead;
    }
    SoLoud::result seek(SoLoud::time, float *, unsigned int) override
    {
        throw std::bad_alloc();
    }
    bool hasEnded() override { return false; }
};

class ThrowingSeekSource final : public SoLoud::AudioSource {
public:
    ThrowingSeekSource()
    {
        mBaseSamplerate = (float)kRate;
        mChannels = 1;
    }
    SoLoud::AudioSourceInstance *createInstance() override
    {
        return new ThrowingSeekInstance();
    }
};

class NopFilterInstance final : public SoLoud::FilterInstance {
public:
    void filter(float * /*aBuffer*/, unsigned int /*aSamples*/,
                unsigned int /*aBufferSize*/, unsigned int /*aChannels*/,
                float /*aSamplerate*/, SoLoud::time /*aTime*/) override {}
};

class NopFilter final : public SoLoud::Filter {
public:
    SoLoud::FilterInstance *createInstance() override
    {
        return new NopFilterInstance();
    }
};

// ---- Engine rig ------------------------------------------------------------

struct World {
    explicit World(unsigned int aResampler, unsigned int aChannels = 1,
                   bool aRenderAhead = false)
        : resampler(aResampler), channels(aChannels)
    {
        s = std::make_unique<Soloud>();
        if (aRenderAhead)
            s->setRenderAheadConfig(256, 2048);
        const SoLoud::result r =
            s->init(0, Soloud::NULLDRIVER, kRate, 512, aChannels);
        EXPECT(r == SoLoud::SO_NO_ERROR, "null backend init failed: %u", r);
        s->setPostClipScaler(1.0f);
        s->setGlobalVolume(1.0f);
        s->setMainResampler(aResampler);
    }

    ~World()
    {
        s->stopAll();
        wavs.clear();
        sources.clear();
        buses.clear();
        filters.clear();
        s->deinit();
    }

    SoLoud::Wav &wav(unsigned int aLength, float aRate = (float)kRate)
    {
        std::vector<float> data(aLength);
        for (unsigned int i = 0; i < aLength; i++)
            data[i] = rampValue(i);
        wavs.push_back(std::make_unique<SoLoud::Wav>());
        const SoLoud::result r = wavs.back()->loadRawWave(
            data.data(), aLength, aRate, 1, true, false);
        EXPECT(r == SoLoud::SO_NO_ERROR, "loadRawWave failed: %u", r);
        return *wavs.back();
    }

    RampSource &rampSource(float aRate = (float)kRate)
    {
        sources.push_back(std::make_unique<RampSource>(aRate));
        return *sources.back();
    }

    SoLoud::Bus &bus(unsigned int aChannels = 0, float aRate = (float)kRate)
    {
        buses.push_back(std::make_unique<SoLoud::Bus>());
        SoLoud::Bus &b = *buses.back();
        b.setChannels(aChannels ? aChannels : channels);
        b.mBaseSamplerate = aRate;
        b.setResampler(resampler);
        return b;
    }

    NopFilter &filter()
    {
        filters.push_back(std::make_unique<NopFilter>());
        return *filters.back();
    }

    // Plays aSound paused on aParent (the main output when null), at unity
    // gain set while paused so the first buffer is not a volume ramp.
    handle play(SoLoud::AudioSource &aSound, SoLoud::Bus *aParent,
                float aLeft = 1.0f, float aRight = 1.0f, float aVolume = 1.0f)
    {
        const handle h = aParent
            ? aParent->play(aSound, aVolume, 0.0f, true)
            : s->play(aSound, aVolume, 0.0f, true);
        EXPECT(h != 0, "play failed");
        s->setPanAbsolute(h, aLeft, aRight);
        s->setVolume(h, aVolume);
        return h;
    }

    SoLoud::AudioSourceInstance *voice(handle aHandle)
    {
        const int i = s->getVoiceFromHandle_internal(aHandle);
        return i < 0 ? nullptr : s->mVoice[i];
    }

    std::vector<float> mix(unsigned int aFrames)
    {
        std::vector<float> out((size_t)aFrames * channels, 0.0f);
        if (aFrames)
            s->mix(out.data(), aFrames);
        return out;
    }

    unsigned int resampler;
    unsigned int channels;
    std::unique_ptr<Soloud> s;
    std::vector<std::unique_ptr<SoLoud::Wav>> wavs;
    std::vector<std::unique_ptr<RampSource>> sources;
    std::vector<std::unique_ptr<SoLoud::Bus>> buses;
    std::vector<std::unique_ptr<NopFilter>> filters;
};

struct Anchor {
    int state = -1;
    double v[SoLoud::PLAYBACK_ANCHOR_VALUES];
    double engineTime = 0;

    double frame() const { return v[0]; }
    double time() const { return v[1]; }
    double rate() const { return v[2]; }
    double lag() const { return v[3]; }
    double base() const { return v[4]; }
    double loopStart() const { return v[5]; }
    double loopEnd() const { return v[6]; }
    double passTime() const { return v[7]; }
    double busHandle() const { return v[8]; }
    bool exact() const
    {
        return state == SoLoud::PLAYBACK_ANCHOR_OK ||
               state == SoLoud::PLAYBACK_ANCHOR_DELAYED;
    }
};

Anchor anchorOf(World &aWorld, handle aHandle)
{
    Anchor a;
    SoLoud::time engineTime = -1;
    const SoLoud::result r =
        aWorld.s->getPlaybackAnchors(&aHandle, 1, &engineTime, a.v, &a.state);
    EXPECT(r == SoLoud::SO_NO_ERROR, "getPlaybackAnchors failed: %u", r);
    a.engineTime = engineTime;
    return a;
}

void expectState(const std::string &aName, World &aWorld, handle aHandle,
                 int aExpected)
{
    const Anchor a = anchorOf(aWorld, aHandle);
    EXPECT(a.state == aExpected, "%s: state %s, expected %s", aName.c_str(),
           stateName(a.state), stateName(aExpected));
    if (!a.exact() && a.state != SoLoud::PLAYBACK_ANCHOR_PAUSED)
    {
        bool allNan = true;
        for (double value : a.v)
            allNan = allNan && std::isnan(value);
        EXPECT(allNan, "%s: a %s anchor leaves its values NaN", aName.c_str(),
               stateName(a.state));
    }
}

// ---- Oracle -----------------------------------------------------------------

// catmullrom() from soloud.cpp, verbatim.
float catmullrom(float t, float p0, float p1, float p2, float p3)
{
    return 0.5f * (
        (2 * p1) +
        (-p0 + p2) * t +
        (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
        (-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t
        );
}

struct Oracle {
    std::string name;
    unsigned int resampler = Soloud::RESAMPLER_LINEAR;
    // The voice's resample history is zero (a new or reset voice): frames
    // before the anchor frame read as 0. Otherwise outputs that need them
    // are not checked.
    bool fresh = false;
    float gain = 1.0f;
    // Upstream 5.6.0 fades a voice back in after active-limit eviction.
    unsigned int reentryFadeFrames = 0;
    unsigned int channel = 0;
    unsigned int channels = 1;
    // Source length in frames, for a voice that does not loop.
    long long length = 0;
    // Each output of an exact anchor must be checked from here on.
    unsigned int minChecked = 32;
};

// Predicts every output at or after the anchor time from aAnchor alone and
// compares it with aOut, which starts at aAnchor.engineTime. Returns the
// number of outputs checked.
unsigned int checkOutputs(const Anchor &aAnchor, const std::vector<float> &aOut,
                          const Oracle &aOracle)
{
    const char *name = aOracle.name.c_str();
    if (!aAnchor.exact())
    {
        EXPECT(false, "%s: anchor is %s, not exact", name,
               stateName(aAnchor.state));
        return 0;
    }
    const double frame = aAnchor.frame();
    const long long a0 = (long long)std::floor(frame);
    const bool looping = aAnchor.loopStart() >= 0;
    const long long ls = looping ? (long long)aAnchor.loopStart() : 0;
    const long long le = looping ? (long long)aAnchor.loopEnd() : 0;
    const double tol =
        (aOracle.resampler == Soloud::RESAMPLER_CATMULLROM ? 8e-3 : 4e-3) *
        kRamp;

    // Source frame a0 + k, or false when it is resample history that is
    // not known.
    auto sample = [&](long long k, float &aValue) {
        if (k < 0)
        {
            aValue = 0.0f;
            return aOracle.fresh;
        }
        long long pos = a0 + k;
        if (looping)
        {
            if (pos >= le)
                pos = ls + (pos - ls) % (le - ls);
        }
        else if (pos >= aOracle.length)
        {
            aValue = 0.0f;
            return true;
        }
        aValue = rampValue(pos);
        return true;
    };

    const size_t outputs = aOut.size() / aOracle.channels;
    unsigned int checked = 0;
    int reported = 0;
    for (size_t i = 0; i < outputs; i++)
    {
        const double t = aAnchor.engineTime + (double)i / kRate;
        if (t < aAnchor.time() - 1e-9)
            continue;
        const double r = (frame - (double)a0) + (t - aAnchor.time()) * aAnchor.rate();
        const double rm = r * (double)kMul;
        const long long q = std::llround(rm);
        if (!(std::fabs(rm - (double)q) < 1e-2))
        {
            EXPECT(false, "%s: output %zu is off the fixed-point grid (%.6f)",
                   name, i, rm);
            return checked;
        }
        const long long nh = q >> 20;
        const int f = (int)(q & (kMul - 1));
        float expected;
        bool known = true;
        float s0, s1, s2, s3;
        switch (aOracle.resampler)
        {
        case Soloud::RESAMPLER_POINT:
            known = sample(nh, s1);
            expected = s1;
            break;
        case Soloud::RESAMPLER_CATMULLROM:
        {
            const bool k0 = sample(nh - 1, s0);
            const bool k1 = sample(nh, s1);
            const bool k2 = sample(nh + 1, s2);
            const bool k3 = sample(nh + 2, s3);
            known = k0 && k1 && k2 && k3;
        }
            expected = catmullrom(f / (float)kMul, s0, s1, s2, s3);
            break;
        default:
        {
            const bool k1 = sample(nh, s1);
            const bool k2 = sample(nh + 1, s2);
            known = k1 && k2;
        }
            expected = s1 + (s2 - s1) * f * (1 / (float)kMul);
            break;
        }
        if (!known)
            continue;
        expected *= aOracle.gain;
        if (i < aOracle.reentryFadeFrames)
            expected *= (float)(i + 1) / (float)aOracle.reentryFadeFrames;
        const float got = aOut[i * aOracle.channels + aOracle.channel];
        ++gAssertions;
        if (!(std::fabs(got - expected) <= tol))
        {
            ++gFailures;
            if (reported++ < 4)
            {
                std::fprintf(stderr,
                             "  FAIL %s: output %zu (source %.4f) is %.4f frames,"
                             " expected %.4f\n",
                             name, i, (double)a0 + q / (double)kMul,
                             got / kRamp, expected / kRamp);
            }
        }
        checked++;
    }
    EXPECT(checked >= aOracle.minChecked, "%s: only %u outputs checked", name,
           checked);
    return checked;
}

// ---- The case matrix ----------------------------------------------------------

enum Placement { ROOT, BUS, NESTED, DELAYED_BUS, FRESH_BUS, PLACEMENTS };
const char *placementName(int p)
{
    static const char *names[] = {"root", "bus", "nested", "delayedBus",
                                  "freshBus"};
    return names[p];
}

enum StepKind { UNIT, RATE_44K, SPEED_075, SPEED_15, STEP_KINDS };
const char *stepName(int s)
{
    static const char *names[] = {"unit", "44.1k", "speed0.75", "speed1.5"};
    return names[s];
}

struct StateSpec {
    const char *name;
    unsigned int length;
    bool looping;
    long long loopStart; // frames
    long long loopEnd;   // frames, -1 for the source end
    unsigned int premix; // outputs mixed before the anchor is read
    unsigned int delay;  // the voice's own start delay
    bool fresh;
    bool usedUp;         // mix one output at a time until the block is used up
};

const StateSpec kStates[] = {
    {"fresh", 8192, false, 0, -1, 0, 0, true, false},
    {"delayedFresh", 8192, false, 0, -1, 0, 37, true, false},
    {"midBlock", 8192, false, 0, -1, 300, 0, false, false},
    {"usedUp", 8192, false, 0, -1, 0, 0, false, true},
    {"afterWrap", 8192, true, 100, 1100, 1030, 0, false, false},
    {"atLoopEnd", 8192, true, 0, 1024, 1024, 0, false, false},
    {"atEofLoopEnd", 2048, true, 0, -1, 2048, 0, false, false},
    {"shortLoop", 8192, true, 200, 500, 700, 0, false, false},
    {"eofLoop", 1500, true, 300, -1, 1400, 0, false, false},
    {"loopEndBeyondEof", 1500, true, 300, 3000, 1400, 0, false, false},
    {"intro", 8192, true, 1000, 1600, 0, 0, true, false},
};

void runMatrixCase(unsigned int aResampler, int aStep, int aPlacement,
                   const StateSpec &aSpec)
{
    const std::string name = std::string("matrix ") + resamplerName(aResampler) +
                             "/" + stepName(aStep) + "/" +
                             placementName(aPlacement) + "/" + aSpec.name;
    gCases++;
    World w(aResampler);

    // The pass the voice plays in.
    SoLoud::Bus *parent = nullptr;
    handle outerBus = 0;
    handle innerBus = 0;
    if (aPlacement != ROOT)
    {
        SoLoud::Bus &b1 = w.bus();
        outerBus = w.play(b1, nullptr);
        parent = &b1;
        if (aPlacement == NESTED)
        {
            SoLoud::Bus &b2 = w.bus();
            innerBus = w.play(b2, &b1);
            w.s->setPause(innerBus, false);
            parent = &b2;
        }
        if (aPlacement != FRESH_BUS)
        {
            w.s->setPause(outerBus, false);
            w.mix(300);
        }
    }

    const float sourceRate = aStep == RATE_44K ? 44100.0f : (float)kRate;
    SoLoud::Wav &wav = w.wav(aSpec.length, sourceRate);
    const handle h = w.play(wav, parent);
    if (aStep == SPEED_075)
        w.s->setRelativePlaySpeed(h, 0.75f);
    if (aStep == SPEED_15)
        w.s->setRelativePlaySpeed(h, 1.5f);
    SoLoud::AudioSourceInstance *v = w.voice(h);
    if (aSpec.looping)
    {
        w.s->setLooping(h, true);
        v->mLoopStartFrame = aSpec.loopStart;
        v->mLoopEndFrame = aSpec.loopEnd;
    }
    if (aSpec.delay)
        w.s->setDelaySamples(h, aSpec.delay);
    if (aPlacement == FRESH_BUS)
        w.s->setPause(outerBus, false);
    w.s->setPause(h, false);

    w.mix(aSpec.premix);
    if (aSpec.usedUp)
    {
        bool reached = false;
        for (int i = 0; i < 4096 && !reached; i++)
        {
            w.mix(1);
            reached = v->mSourceSamplePosition > 0 && v->mLeftoverSamples == 0 &&
                      v->mSrcOffset >= 512 * kMul;
        }
        EXPECT(reached, "%s: the block was never used up", name.c_str());
    }
    if (aPlacement == DELAYED_BUS)
        w.s->setDelaySamples(outerBus, 700);

    const Anchor a = anchorOf(w, h);
    const int expected = (aSpec.delay && !aSpec.premix)
        ? SoLoud::PLAYBACK_ANCHOR_DELAYED
        : SoLoud::PLAYBACK_ANCHOR_OK;
    EXPECT(a.state == expected, "%s: state %s, expected %s", name.c_str(),
           stateName(a.state), stateName(expected));

    // The values that do not depend on timing.
    const double lag = aResampler == Soloud::RESAMPLER_POINT ? 0
        : aResampler == Soloud::RESAMPLER_CATMULLROM ? 2 : 1;
    EXPECT(a.lag() == lag, "%s: lag %g", name.c_str(), a.lag());
    EXPECT(a.base() == sourceRate, "%s: base %g", name.c_str(), a.base());
    const handle expectedBus = aPlacement == NESTED ? innerBus : outerBus;
    EXPECT(a.busHandle() == (double)expectedBus, "%s: bus %g", name.c_str(),
           a.busHandle());
    const float speed = aStep == SPEED_075 ? 0.75f : aStep == SPEED_15 ? 1.5f : 1.0f;
    const unsigned int step =
        (unsigned int)(int)std::floor(sourceRate * speed / (float)kRate * (float)kMul);
    EXPECT(std::fabs(a.rate() - (double)kRate * step / (double)kMul) < 1e-9,
           "%s: rate %.9f", name.c_str(), a.rate());
    if (aSpec.looping)
    {
        const long long le = (aSpec.loopEnd > 0 && aSpec.loopEnd < aSpec.length)
            ? aSpec.loopEnd : aSpec.length;
        EXPECT(a.loopStart() == (double)aSpec.loopStart &&
                   a.loopEnd() == (double)le,
               "%s: loop %g..%g", name.c_str(), a.loopStart(), a.loopEnd());
    }
    else
    {
        EXPECT(a.loopStart() == -1 && a.loopEnd() == -1, "%s: loop %g..%g",
               name.c_str(), a.loopStart(), a.loopEnd());
    }
    if (aPlacement == ROOT)
    {
        EXPECT(a.passTime() == a.engineTime, "%s: pass time %.9f", name.c_str(),
               a.passTime());
    }

    const std::vector<float> out = w.mix(kRender);
    Oracle o;
    o.name = name;
    o.resampler = aResampler;
    o.fresh = aSpec.fresh;
    o.length = aSpec.length;
    checkOutputs(a, out, o);
}

void testMatrix()
{
    std::printf("case matrix\n");
    const unsigned int resamplers[] = {Soloud::RESAMPLER_POINT,
                                       Soloud::RESAMPLER_LINEAR,
                                       Soloud::RESAMPLER_CATMULLROM};
    int skipped = 0;
    for (unsigned int r : resamplers)
    {
        for (int step = 0; step < STEP_KINDS; step++)
        {
            for (int p = 0; p < PLACEMENTS; p++)
            {
                for (const StateSpec &spec : kStates)
                {
                    // A fresh bus has not mixed anything, so only states
                    // that need no premix fit it. Using up a block one
                    // output at a time needs the voice's blocks to end with
                    // a pass: always on the main output, every bus block at
                    // a unit step.
                    if (p == FRESH_BUS && (spec.premix || spec.usedUp))
                    {
                        skipped++;
                        continue;
                    }
                    if (spec.usedUp && p != ROOT && step != UNIT)
                    {
                        skipped++;
                        continue;
                    }
                    runMatrixCase(r, step, p, spec);
                }
            }
        }
    }
    std::printf("  %d combinations left out by design (fresh bus with a premix,"
                " used-up block on a bus at a non-unit step)\n", skipped);
}

// ---- Not exact, not playing, not found -------------------------------------

void testNotFound()
{
    std::printf("not found\n");
    World w(Soloud::RESAMPLER_LINEAR);
    SoLoud::Wav &wav = w.wav(4096);
    const handle h = w.play(wav, nullptr);
    w.s->setPause(h, false);
    const handle group = w.s->createVoiceGroup();
    w.s->addVoiceToGroup(group, h);
    expectState("handle 0", w, 0, SoLoud::PLAYBACK_ANCHOR_NOT_FOUND);
    expectState("bogus handle", w, 0x12345, SoLoud::PLAYBACK_ANCHOR_NOT_FOUND);
    expectState("group handle", w, group, SoLoud::PLAYBACK_ANCHOR_NOT_FOUND);
    const handle stopped = w.play(wav, nullptr);
    w.s->stop(stopped);
    expectState("stopped voice", w, stopped, SoLoud::PLAYBACK_ANCHOR_NOT_FOUND);
    expectState("live voice", w, h, SoLoud::PLAYBACK_ANCHOR_OK);
}

void testArguments()
{
    std::printf("arguments\n");
    World w(Soloud::RESAMPLER_LINEAR);
    SoLoud::Wav &wav = w.wav(4096);
    const handle h = w.play(wav, nullptr);
    double values[SoLoud::PLAYBACK_ANCHOR_VALUES * 65];
    int states[65];
    handle handles[65];
    for (handle &x : handles)
        x = h;
    SoLoud::time t = 0;
    EXPECT(w.s->getPlaybackAnchors(nullptr, 1, &t, values, states) ==
               SoLoud::INVALID_PARAMETER, "null handles");
    EXPECT(w.s->getPlaybackAnchors(handles, 1, nullptr, values, states) ==
               SoLoud::INVALID_PARAMETER, "null time");
    EXPECT(w.s->getPlaybackAnchors(handles, 1, &t, nullptr, states) ==
               SoLoud::INVALID_PARAMETER, "null values");
    EXPECT(w.s->getPlaybackAnchors(handles, 1, &t, values, nullptr) ==
               SoLoud::INVALID_PARAMETER, "null states");
    EXPECT(w.s->getPlaybackAnchors(handles, 0, &t, values, states) ==
               SoLoud::INVALID_PARAMETER, "count 0");
    EXPECT(w.s->getPlaybackAnchors(handles, 65, &t, values, states) ==
               SoLoud::INVALID_PARAMETER, "count 65");
    EXPECT(w.s->getPlaybackAnchors(handles, 64, &t, values, states) ==
               SoLoud::SO_NO_ERROR, "count 64");

    // Several handles in one call, each with its own slot.
    w.s->setPause(h, false);
    w.mix(300);
    const handle other = w.play(wav, nullptr);
    handle mixed[3] = {h, 0x12345, other};
    EXPECT(w.s->getPlaybackAnchors(mixed, 3, &t, values, states) ==
               SoLoud::SO_NO_ERROR, "three handles");
    EXPECT(states[0] == SoLoud::PLAYBACK_ANCHOR_OK &&
               states[1] == SoLoud::PLAYBACK_ANCHOR_NOT_FOUND &&
               states[2] == SoLoud::PLAYBACK_ANCHOR_PAUSED,
           "three handles: %s %s %s", stateName(states[0]),
           stateName(states[1]), stateName(states[2]));
    EXPECT(values[0] == 512 && std::isnan(values[SoLoud::PLAYBACK_ANCHOR_VALUES]) &&
               values[2 * SoLoud::PLAYBACK_ANCHOR_VALUES] == 0,
           "three handles: frames %g %g %g", values[0],
           values[SoLoud::PLAYBACK_ANCHOR_VALUES],
           values[2 * SoLoud::PLAYBACK_ANCHOR_VALUES]);
    EXPECT(t == w.s->mStreamTime && t == 300.0 / kRate,
           "engine time %.9f", t);

    // An engine that never started.
    Soloud idle;
    EXPECT(idle.getPlaybackAnchors(handles, 1, &t, values, states) ==
               SoLoud::UNKNOWN_ERROR, "engine not started");
}

void testPaused()
{
    std::printf("paused\n");
    World w(Soloud::RESAMPLER_LINEAR);
    SoLoud::Wav &wav = w.wav(4096);
    const handle h = w.play(wav, nullptr);
    Anchor a = anchorOf(w, h);
    EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_PAUSED && a.frame() == 0 &&
               std::isnan(a.time()) && a.busHandle() == 0 &&
               a.passTime() == a.engineTime && a.lag() == 1 && a.rate() == kRate,
           "new paused voice: %s frame %g time %g bus %g", stateName(a.state),
           a.frame(), a.time(), a.busHandle());
    w.s->setPause(h, false);
    w.mix(300);
    w.s->setPause(h, true);
    a = anchorOf(w, h);
    EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_PAUSED && a.frame() == 512 &&
               std::isnan(a.time()),
           "paused mid-block: %s frame %g", stateName(a.state), a.frame());

    // On a bus and on a nested bus: the bus handle is the nearest bus, the
    // pass time is the one an unpaused sibling reports.
    for (int nested = 0; nested < 2; nested++)
    {
        const char *name = nested ? "paused on a nested bus" : "paused on a bus";
        World b(Soloud::RESAMPLER_CATMULLROM);
        SoLoud::Bus &b1 = b.bus();
        const handle bh1 = b.play(b1, nullptr);
        b.s->setPause(bh1, false);
        SoLoud::Bus *parent = &b1;
        handle nearest = bh1;
        if (nested)
        {
            SoLoud::Bus &b2 = b.bus();
            nearest = b.play(b2, &b1);
            b.s->setPause(nearest, false);
            parent = &b2;
        }
        b.mix(300);
        SoLoud::Wav &bw = b.wav(4096);
        const handle sibling = b.play(bw, parent);
        b.s->setPause(sibling, false);
        const handle paused = b.play(bw, parent);
        const Anchor s = anchorOf(b, sibling);
        const Anchor p = anchorOf(b, paused);
        EXPECT(s.state == SoLoud::PLAYBACK_ANCHOR_OK, "%s: sibling %s", name,
               stateName(s.state));
        EXPECT(p.state == SoLoud::PLAYBACK_ANCHOR_PAUSED &&
                   p.busHandle() == (double)nearest &&
                   p.passTime() == s.passTime() && p.frame() == 0,
               "%s: %s bus %g pass %.9f / %.9f", name, stateName(p.state),
               p.busHandle(), p.passTime(), s.passTime());

        // A paused bus holds its children.
        b.s->setPause(nearest, true);
        expectState(std::string(name) + ", bus paused", b, sibling,
                    SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING);
    }
}

void testFilters()
{
    std::printf("filters\n");
    {
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(4096);
        wav.setFilter(0, &w.filter());
        const handle h = w.play(wav, nullptr);
        w.s->setPause(h, false);
        expectState("own filter", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    for (unsigned int r : {Soloud::RESAMPLER_POINT, Soloud::RESAMPLER_LINEAR,
                           Soloud::RESAMPLER_CATMULLROM})
    {
        World w(r);
        SoLoud::Bus &bus = w.bus();
        bus.setFilter(0, &w.filter());
        const handle b = w.play(bus, nullptr);
        w.s->setPause(b, false);
        w.mix(300);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, &bus);
        w.s->setPause(h, false);
        w.mix(100);
        const Anchor a = anchorOf(w, h);
        Oracle o;
        o.name = std::string("filtered bus/") + resamplerName(r);
        o.resampler = r;
        o.length = 8192;
        checkOutputs(a, w.mix(kRender), o);
    }
}

void testInexact()
{
    std::printf("inexact\n");
    auto rootVoice = [](World &w, unsigned int aPremix = 300) {
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, nullptr);
        w.s->setPause(h, false);
        w.mix(aPremix);
        return h;
    };
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.voice(h)->mFlags |= SoLoud::AudioSourceInstance::REALTIME_DIRECT;
        expectState("realtime direct", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.s->fadeRelativePlaySpeed(h, 2.0f, 1.0);
        expectState("speed fade", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.s->schedulePause(h, 1.0);
        expectState("scheduled pause", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.s->scheduleStop(h, 1.0);
        expectState("scheduled stop", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.s->scheduleStopAt(h, w.s->mStreamTime + 1.0);
        expectState("scheduled stop at", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        RampSource &src = w.rampSource();
        const handle h = w.play(src, nullptr);
        w.s->setPause(h, false);
        w.mix(300);
        expectState("source without a cursor", w, h,
                    SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        w.voice(h)->rewind();
        expectState("cursor moved behind the counter", w, h,
                    SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        const handle h = rootVoice(w);
        // Only the 3D update sets INAUDIBLE; set it the way it does.
        w.s->setInaudibleBehavior(h, true, false);
        w.voice(h)->mFlags |= SoLoud::AudioSourceInstance::INAUDIBLE;
        expectState("inaudible, ticking", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }

    // More candidates than active slots: which voices the next mix keeps
    // depends on volumes.
    {
        World w(Soloud::RESAMPLER_LINEAR);
        w.s->setMaxActiveVoiceCount(2);
        SoLoud::Wav &wav = w.wav(8192);
        handle hs[3];
        for (handle &h : hs)
        {
            h = w.play(wav, nullptr);
            w.s->setPause(h, false);
        }
        expectState("over the limit, before a mix", w, hs[0],
                    SoLoud::PLAYBACK_ANCHOR_INEXACT);
        w.mix(300);
        expectState("over the limit", w, hs[0], SoLoud::PLAYBACK_ANCHOR_INEXACT);
        w.s->stop(hs[2]);
        expectState("back under the limit", w, hs[0], SoLoud::PLAYBACK_ANCHOR_OK);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        w.s->setMaxActiveVoiceCount(2);
        SoLoud::Wav &wav = w.wav(8192);
        handle hs[3];
        for (handle &h : hs)
        {
            h = w.play(wav, nullptr);
            // Ticked while inaudible: every voice must live, more than fit.
            w.s->setInaudibleBehavior(h, true, false);
            w.s->setPause(h, false);
        }
        w.mix(300);
        EXPECT(!w.s->mActiveVoiceDirty,
               "must-live overflow: the mix ran with the over-full list");
        for (handle h : hs)
        {
            expectState("must-live overflow", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
        }
    }

    // Bus chains that do not step one frame per output on whole frames.
    auto busChain = [](World &w, SoLoud::Bus &aBus, handle &aBusHandle) {
        aBusHandle = w.play(aBus, nullptr);
        w.s->setPause(aBusHandle, false);
        w.mix(300);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, &aBus);
        w.s->setPause(h, false);
        w.mix(100);
        return h;
    };
    {
        World w(Soloud::RESAMPLER_LINEAR);
        handle b;
        const handle h = busChain(w, w.bus(0, 44100.0f), b);
        expectState("44.1k bus", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        handle b;
        SoLoud::Bus &bus = w.bus();
        const handle h = busChain(w, bus, b);
        w.s->setRelativePlaySpeed(b, 2.0f);
        expectState("speed-2 bus", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        handle b;
        SoLoud::Bus &bus = w.bus();
        const handle h = busChain(w, bus, b);
        w.s->setLooping(b, true);
        w.voice(b)->mLoopEndFrame = 4000;
        expectState("bus with a bounded loop", w, h,
                    SoLoud::PLAYBACK_ANCHOR_INEXACT);
    }
    {
        // A bus that once ran at 0.75 keeps a fractional phase.
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Bus &bus = w.bus();
        const handle b = w.play(bus, nullptr);
        w.s->setRelativePlaySpeed(b, 0.75f);
        w.s->setPause(b, false);
        w.mix(1);
        EXPECT(w.voice(b)->mSrcOffset % kMul != 0, "bus phase is whole");
        w.s->setRelativePlaySpeed(b, 1.0f);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, &bus);
        w.s->setPause(h, false);
        w.mix(100);
        expectState("bus with a fractional phase", w, h,
                    SoLoud::PLAYBACK_ANCHOR_INEXACT);

        // A group start on that bus keeps the main-output delay.
        const handle member = w.play(wav, &bus);
        const handle group = w.s->createVoiceGroup();
        w.s->addVoiceToGroup(group, member);
        const SoLoud::time now = w.s->mStreamTime;
        const SoLoud::time target = now + 1000.4 / kRate;
        EXPECT(w.s->scheduleVoiceGroupStartAt(group, member, 1, target) ==
                   SoLoud::VOICE_GROUP_START_SUCCESS, "group start");
        EXPECT(w.voice(member)->mDelaySamples ==
                   (unsigned int)std::floor((target - now) * kRate + 0.5),
               "fractional-phase bus: delay %u", w.voice(member)->mDelaySamples);
    }
    for (unsigned int depth : {8u, 9u})
    {
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Bus *parent = nullptr;
        for (unsigned int i = 0; i < depth; i++)
        {
            SoLoud::Bus &b = w.bus();
            const handle bh = w.play(b, parent);
            w.s->setPause(bh, false);
            parent = &b;
        }
        w.mix(300);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, parent);
        w.s->setPause(h, false);
        w.mix(100);
        expectState(std::to_string(depth) + " nested buses", w, h,
                    depth > 8 ? SoLoud::PLAYBACK_ANCHOR_INEXACT
                              : SoLoud::PLAYBACK_ANCHOR_OK);
    }
}

void testNotPlaying()
{
    std::printf("not playing\n");
    {
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, nullptr);
        w.s->setPause(h, false);
        w.mix(300);
        w.s->setInaudibleBehavior(h, false, false);
        w.voice(h)->mFlags |= SoLoud::AudioSourceInstance::INAUDIBLE;
        expectState("inaudible", w, h, SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(600);
        const handle h = w.play(wav, nullptr);
        w.s->setAutoStop(h, false);
        w.s->setPause(h, false);
        w.mix(2000);
        expectState("ended source", w, h, SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING);
    }
    {
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, nullptr);
        w.s->setRelativePlaySpeed(h, 1e-7f);
        w.s->setPause(h, false);
        expectState("zero step", w, h, SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING);
    }
}

void testRenderAhead()
{
    std::printf("render ahead\n");
    World w(Soloud::RESAMPLER_LINEAR, 1, true);
    SoLoud::Wav &wav = w.wav(8192);
    const handle h = w.play(wav, nullptr);
    w.s->setPause(h, false);
    EXPECT(w.s->isRenderAheadEnabled() && w.s->mRenderRing.isInited(),
           "the render-ahead ring is not set up");
    expectState("render ahead", w, h, SoLoud::PLAYBACK_ANCHOR_RENDER_AHEAD);
}

// ---- Voices that lose and regain their slot -------------------------------

void testSlots()
{
    std::printf("slots\n");
    for (unsigned int r : {Soloud::RESAMPLER_POINT, Soloud::RESAMPLER_LINEAR,
                           Soloud::RESAMPLER_CATMULLROM})
    {
        // setMaxActiveVoiceCount resets every voice's resampler state.
        World w(r);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, nullptr);
        w.s->setPause(h, false);
        w.mix(300);
        w.s->setMaxActiveVoiceCount(8);
        const Anchor a = anchorOf(w, h);
        EXPECT(a.frame() == 512, "re-slotted: frame %g", a.frame());
        Oracle o;
        o.name = std::string("re-slotted/") + resamplerName(r);
        o.resampler = r;
        o.fresh = true;
        o.length = 8192;
        checkOutputs(a, w.mix(kRender), o);
    }
    for (unsigned int r : {Soloud::RESAMPLER_POINT, Soloud::RESAMPLER_LINEAR,
                           Soloud::RESAMPLER_CATMULLROM})
    {
        // A quiet voice is evicted by two louder silent ones, then comes
        // back when they stop.
        World w(r);
        w.s->setMaxActiveVoiceCount(2);
        SoLoud::Wav &wav = w.wav(8192);
        std::vector<float> zeros(8192, 0.0f);
        w.wavs.push_back(std::make_unique<SoLoud::Wav>());
        w.wavs.back()->loadRawWave(zeros.data(), 8192, (float)kRate, 1, true, false);
        SoLoud::Wav &silent = *w.wavs.back();
        const handle a = w.play(wav, nullptr, 1.0f, 1.0f, 0.5f);
        w.s->setPause(a, false);
        w.mix(300);
        handle loud[2];
        for (handle &h : loud)
        {
            h = w.play(silent, nullptr);
            w.s->setPause(h, false);
        }
        const unsigned long long before = w.voice(a)->mSourceSamplePosition;
        w.mix(600);
        EXPECT(w.voice(a)->mSourceSamplePosition == before,
               "evicted voice kept reading");
        expectState("evicted", w, a, SoLoud::PLAYBACK_ANCHOR_INEXACT);
        for (handle h : loud)
            w.s->stop(h);
        EXPECT(w.voice(a)->mResampleData[0] == nullptr &&
                   w.voice(a)->mLeftoverSamples > 0 && w.voice(a)->mLeftMix,
               "eviction must leave a lost block and a pending fade-in");
        const Anchor an = anchorOf(w, a);
        EXPECT(an.frame() == (double)before &&
                   std::fabs(an.time() - an.engineTime - an.lag() / an.rate())
                       < 1e-12,
               "a stolen channel must anchor the next block after resampler lag");
        Oracle o;
        o.name = std::string("back from eviction/") + resamplerName(r);
        o.resampler = r;
        o.gain = 0.5f;
        o.reentryFadeFrames = (unsigned int)(0.01 * kRate);
        o.length = 8192;
        checkOutputs(an, w.mix(kRender), o);
    }
}

// ---- The next output is already past the next unread frame ---------------

void testAhead()
{
    std::printf("ahead\n");
    // Point at 1.5: the first block takes 342 outputs and leaves the read
    // position one frame into the next block.
    for (int looping = 1; looping >= 0; looping--)
    {
        World w(Soloud::RESAMPLER_POINT);
        SoLoud::Wav &wav = w.wav(looping ? 8192 : 513);
        const handle h = w.play(wav, nullptr);
        w.s->setRelativePlaySpeed(h, 1.5f);
        w.s->setAutoStop(h, false);
        if (looping)
        {
            w.s->setLooping(h, true);
            w.voice(h)->mLoopStartFrame = 0;
            w.voice(h)->mLoopEndFrame = 513;
        }
        w.s->setPause(h, false);
        w.mix(342);
        SoLoud::AudioSourceInstance *v = w.voice(h);
        EXPECT(v->mLeftoverSamples == 0 && v->mSrcOffset == 513 * kMul,
               "ahead: leftover %u offset %lld", v->mLeftoverSamples,
               (long long)v->mSrcOffset);
        const Anchor a = anchorOf(w, h);
        if (!looping)
        {
            EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING,
                   "ahead past the end: %s", stateName(a.state));
            continue;
        }
        EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_OK && a.frame() == 0 &&
                   a.time() == a.engineTime,
               "ahead after a wrap: %s frame %g time %.9f / %.9f",
               stateName(a.state), a.frame(), a.time(), a.engineTime);
        Oracle o;
        o.name = "ahead after a wrap";
        o.resampler = Soloud::RESAMPLER_POINT;
        checkOutputs(a, w.mix(kRender), o);
    }
}

// ---- Bus-aware group starts ------------------------------------------------

void testGroupStart()
{
    std::printf("group start\n");
    const unsigned int resamplers[] = {Soloud::RESAMPLER_POINT,
                                       Soloud::RESAMPLER_LINEAR,
                                       Soloud::RESAMPLER_CATMULLROM};
    // 0: a running bus, 1: a nested running bus, 2: a fresh bus.
    for (unsigned int r : resamplers)
    {
        for (int kind = 0; kind < 3; kind++)
        {
            static const char *kinds[] = {"running bus", "nested bus", "fresh bus"};
            const std::string name =
                std::string("group start on a ") + kinds[kind] + "/" + resamplerName(r);
            World w(r);
            SoLoud::Bus &b1 = w.bus();
            const handle bh1 = w.play(b1, nullptr);
            w.s->setPause(bh1, false);
            SoLoud::Bus *parent = &b1;
            if (kind == 1)
            {
                SoLoud::Bus &b2 = w.bus();
                const handle bh2 = w.play(b2, &b1);
                w.s->setPause(bh2, false);
                parent = &b2;
            }
            if (kind != 2)
                w.mix(300);
            SoLoud::Wav &wav = w.wav(8192);
            const handle h = w.play(wav, parent);
            const handle group = w.s->createVoiceGroup();
            w.s->addVoiceToGroup(group, h);
            const SoLoud::time target = w.s->mStreamTime + 2400.3 / kRate;
            EXPECT(w.s->scheduleVoiceGroupStartAt(group, h, 1, target) ==
                       SoLoud::VOICE_GROUP_START_SUCCESS, "%s: start", name.c_str());
            const Anchor a = anchorOf(w, h);
            EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_DELAYED, "%s: %s",
                   name.c_str(), stateName(a.state));
            const double heard = target + a.lag() / a.rate();
            EXPECT(std::fabs(a.time() - heard) <= 0.5 / kRate + 1e-9,
                   "%s: heard at %.9f, asked %.9f", name.c_str(), a.time(), heard);
            Oracle o;
            o.name = name;
            o.resampler = r;
            o.fresh = true;
            o.length = 8192;
            checkOutputs(a, w.mix(4000), o);
        }
    }
    {
        // A deadline before the bus's next block is heard starts with it.
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Bus &b = w.bus();
        const handle bh = w.play(b, nullptr);
        w.s->setPause(bh, false);
        w.mix(300);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, &b);
        const handle group = w.s->createVoiceGroup();
        w.s->addVoiceToGroup(group, h);
        const SoLoud::time target = w.s->mStreamTime + 50.0 / kRate;
        EXPECT(w.s->scheduleVoiceGroupStartAt(group, h, 1, target) ==
                   SoLoud::VOICE_GROUP_START_SUCCESS, "early deadline: start");
        const Anchor a = anchorOf(w, h);
        EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_OK && a.passTime() > target &&
                   std::fabs(a.time() - (a.passTime() + 1.0 / kRate)) < 1e-12,
               "early deadline: %s pass %.9f time %.9f target %.9f",
               stateName(a.state), a.passTime(), a.time(), target);
        Oracle o;
        o.name = "early deadline";
        o.fresh = true;
        o.length = 8192;
        checkOutputs(a, w.mix(kRender), o);
    }
    {
        // A main-output member counts from the engine time.
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(8192);
        const handle running = w.play(wav, nullptr);
        w.s->setPause(running, false);
        w.mix(300);
        const handle h = w.play(wav, nullptr);
        const handle group = w.s->createVoiceGroup();
        w.s->addVoiceToGroup(group, h);
        const SoLoud::time now = w.s->mStreamTime;
        const SoLoud::time target = now + 777.6 / kRate;
        EXPECT(w.s->scheduleVoiceGroupStartAt(group, h, 1, target) ==
                   SoLoud::VOICE_GROUP_START_SUCCESS, "root member: start");
        EXPECT(w.voice(h)->mDelaySamples ==
                   (unsigned int)std::floor((target - now) * kRate + 0.5),
               "root member: delay %u", w.voice(h)->mDelaySamples);

        const handle late = w.play(wav, nullptr);
        const handle lateGroup = w.s->createVoiceGroup();
        w.s->addVoiceToGroup(lateGroup, late);
        EXPECT(w.s->scheduleVoiceGroupStartAt(lateGroup, late, 1, now - 0.001) ==
                   SoLoud::VOICE_GROUP_START_DEADLINE_REACHED, "past deadline");
    }
}

// ---- The source cursor agrees with the frame counter ---------------------

void testCursorTruth()
{
    std::printf("cursor truth\n");
    for (int bounded = 1; bounded >= 0; bounded--)
    {
        // A loop start given in seconds, 0.6 of a frame past frame 700: the
        // wrap lands on frame 700 (the frame the loop region names), not on
        // the nearest frame to the time.
        const char *name = bounded ? "loop point in seconds, bounded"
                                   : "loop point in seconds, at the source end";
        World w(Soloud::RESAMPLER_POINT);
        SoLoud::Wav &wav = w.wav(bounded ? 8192 : 1500);
        const handle h = w.play(wav, nullptr);
        w.s->setLooping(h, true);
        w.s->setLoopPoint(h, 700.6 / kRate);
        if (bounded)
            w.voice(h)->mLoopEndFrame = 2000;
        w.s->setPause(h, false);
        w.mix(bounded ? 2100 : 1600);
        SoLoud::AudioSourceInstance *v = w.voice(h);
        uint64_t cursor = 0, length = 0;
        EXPECT(v->fork_getSourceCursor(cursor, length) &&
                   cursor == v->mSourceSamplePosition,
               "%s: cursor %llu, counter %llu", name,
               (unsigned long long)cursor,
               (unsigned long long)v->mSourceSamplePosition);
        const Anchor a = anchorOf(w, h);
        EXPECT(a.loopStart() == 700, "%s: loop start %g", name, a.loopStart());
        Oracle o;
        o.name = name;
        o.resampler = Soloud::RESAMPLER_POINT;
        checkOutputs(a, w.mix(kRender), o);
    }
    {
        // A seek to a time between two frames goes to the nearest one, and
        // the counter follows the cursor.
        World w(Soloud::RESAMPLER_LINEAR);
        SoLoud::Wav &wav = w.wav(8192);
        const handle h = w.play(wav, nullptr);
        w.s->setPause(h, false);
        w.mix(300);
        w.s->seek(h, 1000.6 / kRate);
        SoLoud::AudioSourceInstance *v = w.voice(h);
        uint64_t cursor = 0, length = 0;
        EXPECT(v->fork_getSourceCursor(cursor, length) && cursor == 1001 &&
                   v->mSourceSamplePosition == 1001,
               "seek between frames: cursor %llu counter %llu",
               (unsigned long long)cursor,
               (unsigned long long)v->mSourceSamplePosition);
        const Anchor a = anchorOf(w, h);
        EXPECT(a.frame() == 1001, "seek between frames: frame %g", a.frame());
        Oracle o;
        o.name = "seek between frames";
        o.length = 8192;
        checkOutputs(a, w.mix(kRender), o);
    }
    {
        // A long source: the frame is exact far beyond float precision.
        World w(Soloud::RESAMPLER_LINEAR);
        const unsigned int frames = 2410000;
        SoLoud::Wav &wav = w.wav(frames, 8000.0f);
        const handle h = w.play(wav, nullptr);
        w.s->seek(h, 2400001.0 / 8000.0);
        const Anchor a = anchorOf(w, h);
        EXPECT(a.state == SoLoud::PLAYBACK_ANCHOR_PAUSED && a.frame() == 2400001,
               "long source: %s frame %.3f", stateName(a.state), a.frame());
    }
}

// ---- End to end: splice an incoming voice onto an outgoing one ------------

void spliceCase(unsigned int aResampler, float aSourceRate, bool aOnBus)
{
    const std::string name = std::string("splice ") + resamplerName(aResampler) +
                             (aSourceRate == (float)kRate ? "/unit" : "/44.1k") +
                             (aOnBus ? "/bus" : "/root");
    gCases++;
    World w(aResampler, 2);
    SoLoud::Bus *parent = nullptr;
    if (aOnBus)
    {
        SoLoud::Bus &b = w.bus(2);
        const handle bh = w.play(b, nullptr);
        w.s->setPause(bh, false);
        parent = &b;
    }
    SoLoud::Wav &wav = w.wav(4000, aSourceRate);
    auto loop = [&](handle h) {
        w.s->setLooping(h, true);
        w.voice(h)->mLoopStartFrame = 0;
        w.voice(h)->mLoopEndFrame = 3000;
    };
    // The outgoing voice on the left, the incoming one on the right.
    const handle out = w.play(wav, parent, 1.0f, 0.0f);
    loop(out);
    w.s->setPause(out, false);
    w.mix(3500);
    const handle in = w.play(wav, parent, 0.0f, 1.0f);
    loop(in);

    handle both[2] = {out, in};
    double values[2 * SoLoud::PLAYBACK_ANCHOR_VALUES];
    int states[2];
    SoLoud::time now = 0;
    w.s->getPlaybackAnchors(both, 2, &now, values, states);
    EXPECT(states[0] == SoLoud::PLAYBACK_ANCHOR_OK &&
               states[1] == SoLoud::PLAYBACK_ANCHOR_PAUSED,
           "%s: states %s %s", name.c_str(), stateName(states[0]),
           stateName(states[1]));
    const double *o = values;
    const double *i = values + SoLoud::PLAYBACK_ANCHOR_VALUES;

    // The start time: no earlier than the outgoing anchor, the incoming
    // pass and a margin, on the incoming pass's output grid.
    const double grid = i[7];
    const double t0 = std::max({o[1], grid, now + 64.0 / kRate});
    const double start = grid + std::ceil((t0 - grid) * kRate) / kRate;
    const double heard = start + i[3] / i[2];
    double x = o[0] + (heard - o[1]) * o[2];
    if (x >= o[6])
        x = o[5] + std::fmod(x - o[5], o[6] - o[5]);
    const long long k = std::llround(x);
    w.s->seek(in, (double)k / aSourceRate);
    const Anchor seeked = anchorOf(w, in);
    EXPECT(seeked.state == SoLoud::PLAYBACK_ANCHOR_PAUSED &&
               seeked.frame() == (double)k,
           "%s: seeked to %g, wanted %lld", name.c_str(), seeked.frame(), k);
    const handle group = w.s->createVoiceGroup();
    w.s->addVoiceToGroup(group, in);
    EXPECT(w.s->scheduleVoiceGroupStartAt(group, in, 1, start) ==
               SoLoud::VOICE_GROUP_START_SUCCESS, "%s: start", name.c_str());

    const SoLoud::time mixStart = w.s->mStreamTime;
    const std::vector<float> buf = w.mix(4000);
    const bool unit = aSourceRate == (float)kRate;
    const double period = o[6] - o[5];
    unsigned int compared = 0;
    int reported = 0;
    for (size_t n = 0; n < buf.size() / 2; n++)
    {
        const double t = mixStart + (double)n / kRate;
        if (t < heard + 2.0 / kRate)
            continue;
        if (!unit)
        {
            // Interpolating across the loop seam mixes the two ends of the
            // ramp, so half a frame of phase there is a large difference.
            // Catmull-Rom reads up to two frames past the heard one.
            double p = o[0] + (t - o[1]) * o[2] - o[5];
            p = std::fmod(p, period);
            if (p < 3.0 || p > period - 3.0)
                continue;
        }
        const float left = buf[n * 2];
        const float right = buf[n * 2 + 1];
        // The incoming voice starts on the nearest whole frame, up to half a
        // frame off the outgoing phase: half a frame of ramp when
        // interpolating, a whole frame where the point resampler's two
        // phases fall either side of a frame.
        const double tol = unit ? 0.0
            : aResampler == Soloud::RESAMPLER_POINT ? kRamp * (1 + 1e-3)
            : 0.5 * kRamp + 8e-3 * kRamp;
        ++gAssertions;
        if (!(std::fabs(left - right) <= tol))
        {
            ++gFailures;
            if (reported++ < 4)
            {
                std::fprintf(stderr,
                             "  FAIL %s: output %zu outgoing %.4f incoming %.4f\n",
                             name.c_str(), n, left / kRamp, right / kRamp);
            }
        }
        compared++;
    }
    EXPECT(compared > 2000, "%s: only %u outputs compared", name.c_str(), compared);
}

void testSplice()
{
    std::printf("splice\n");
    for (unsigned int r : {Soloud::RESAMPLER_POINT, Soloud::RESAMPLER_LINEAR,
                           Soloud::RESAMPLER_CATMULLROM})
    {
        for (float rate : {(float)kRate, 44100.0f})
        {
            spliceCase(r, rate, false);
            spliceCase(r, rate, true);
        }
    }
}

// A repeating voice mixes overlapping passes, so it has no single exact
// source cursor. Seeking must keep the repeat cursor's target frame.
void testRepeatingCursor()
{
    std::printf("repeating cursor\n");
    gCases++;
    World w(Soloud::RESAMPLER_LINEAR);
    auto &wav = w.wav(kRate * 4);
    const handle h = w.s->playScheduled(0.0, wav, 1.0f, 0.0f,
                                          0, 1.0f, false, 0.0, 0.0, -1, -1,
                                          0.25);
    EXPECT(h != 0, "repeating play failed");
    expectState("repeating before mix", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    w.mix(1024);
    expectState("repeating after mix", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    EXPECT(w.s->seek(h, 2.0) == SoLoud::SO_NO_ERROR, "repeating seek failed");
    expectState("repeating after seek", w, h, SoLoud::PLAYBACK_ANCHOR_INEXACT);
    const auto *voice = w.voice(h);
    EXPECT(voice && voice->mSourceSamplePosition == kRate * 2,
           "repeating seek counter must equal the target frame");
}

// A source seek that throws: Soloud::seek returns an error and leaves the
// audio mutex unlocked, so another thread can still use the engine.
void testSeekThrows()
{
    std::printf("seek throws\n");
    gCases++;
    World w(Soloud::RESAMPLER_LINEAR);
    ThrowingSeekSource source; // destroyed first: its destructor uses the engine
    const handle h = w.play(source, nullptr);
    SoLoud::result r = SoLoud::SO_NO_ERROR;
    try
    {
        r = w.s->seek(h, 1.0);
    }
    catch (...)
    {
        // The audio mutex is left locked, so the engine cannot shut down.
        std::printf("FAIL: an exception escaped Soloud::seek\n");
        std::fflush(stdout);
        std::_Exit(1);
    }
    EXPECT(r == SoLoud::OUT_OF_MEMORY, "seek result %u", r);

    // A lock left held would hang this thread on its next engine call, so
    // another thread checks it, with a deadline.
    std::atomic<bool> done{false};
    Soloud *engine = w.s.get();
    std::thread other([&done, engine, h] {
        handle hs[1] = {h};
        double values[SoLoud::PLAYBACK_ANCHOR_VALUES];
        int states[1];
        SoLoud::time t = 0;
        engine->getPlaybackAnchors(hs, 1, &t, values, states);
        done.store(true);
    });
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!done.load())
    {
        std::printf("FAIL: the audio mutex is still locked after the seek\n");
        std::fflush(stdout);
        std::_Exit(1);
    }
    other.join();
    w.s->stop(h);
}

} // namespace

int main()
{
    testArguments();
    testNotFound();
    testPaused();
    testFilters();
    testInexact();
    testNotPlaying();
    testRenderAhead();
    testSlots();
    testAhead();
    testGroupStart();
    testCursorTruth();
    testSplice();
    testSeekThrows();
    testRepeatingCursor();
    testMatrix();

    std::printf("%d cases, %d assertions, %d failures\n", gCases, gAssertions,
                gFailures);
    if (gFailures)
    {
        std::printf("FAIL\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
