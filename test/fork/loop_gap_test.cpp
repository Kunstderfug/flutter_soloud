// Standalone tests for Soloud::setLoopGap, the fork's silence between two
// loops (soloud_core_looping.cpp, soloud_fork_playback.h).
//
// Every voice plays a ramp through the point resampler: source frame i has
// the value (i + 1) * 2^-20, so each output sample names the source frame it
// carries, and 0 is silence. The tests compare whole mixes frame by frame.
//
// Build and run from the flutter_soloud repository root with:
//
//   ./test/fork/run_loop_gap_test.sh

#include "soloud.h"
#include "soloud_audiosource.h"
#include "soloud_wav.h"
#include "native_audio_decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

// The OS decoder fallback of Wav, not used here (every sound is raw PCM).
DecodedAudioData NativeAudioDecoder::decodeFile(const char *)
{
    DecodedAudioData r;
    r.errorMessage = "stubbed in loop_gap_test";
    return r;
}
DecodedAudioData NativeAudioDecoder::decodeMemory(const unsigned char *, size_t)
{
    DecodedAudioData r;
    r.errorMessage = "stubbed in loop_gap_test";
    return r;
}

namespace {

using SoLoud::handle;
using SoLoud::Soloud;

constexpr unsigned int kRate = 48000;
constexpr unsigned int kBlock = 512; // SAMPLE_GRANULARITY
constexpr double kRamp = 1.0 / 1048576.0;
constexpr long long kSilence = -1;

int gFailures = 0;
int gAssertions = 0;

#define EXPECT(condition, format, ...) do { \
    ++gAssertions; \
    if (!(condition)) { \
        ++gFailures; \
        std::fprintf(stderr, "  FAIL [%s:%d] " format "\n", \
                     __FILE__, __LINE__, ##__VA_ARGS__); \
    } \
} while (0)

// Exact in float for every frame below 2^24.
float rampValue(long long aFrame)
{
    return (float)((double)(aFrame + 1) * kRamp);
}

double seconds(long long aFrames, double aRate = kRate)
{
    return (double)aFrames / aRate;
}

struct World {
    explicit World(unsigned int aChannels = 1, bool aRenderAhead = false)
        : channels(aChannels)
    {
        if (aRenderAhead)
            s.setRenderAheadConfig(256, 4096);
        const SoLoud::result r =
            s.init(0, Soloud::NULLDRIVER, kRate, 512, aChannels);
        EXPECT(r == SoLoud::SO_NO_ERROR, "null backend init failed: %u", r);
        s.setPostClipScaler(1.0f);
        s.setGlobalVolume(1.0f);
        s.setMainResampler(Soloud::RESAMPLER_POINT);
    }

    ~World()
    {
        s.stopAll();
        wavs.clear();
        s.deinit();
    }

    // aChannels planar ramps; channel c is the ramp times (-1)^c.
    SoLoud::Wav &wav(unsigned int aLength, float aRate = (float)kRate,
                     unsigned int aChannels = 1)
    {
        std::vector<float> data((size_t)aLength * aChannels);
        for (unsigned int c = 0; c < aChannels; c++)
            for (unsigned int i = 0; i < aLength; i++)
                data[(size_t)c * aLength + i] = (c % 2 ? -1 : 1) * rampValue(i);
        wavs.push_back(std::make_unique<SoLoud::Wav>());
        const SoLoud::result r = wavs.back()->loadRawWave(
            data.data(), aLength * aChannels, aRate, aChannels, true, false);
        EXPECT(r == SoLoud::SO_NO_ERROR, "loadRawWave failed: %u", r);
        return *wavs.back();
    }

    // Paused and looping [aIn, aOut) (aOut 0: the natural end), at unity gain
    // set while paused so the first buffer is not a volume ramp.
    handle play(SoLoud::AudioSource &aSound, long long aIn, long long aOut,
                double aGap, float aLeft = 1.0f, float aRight = 1.0f)
    {
        const double rate = aSound.mBaseSamplerate;
        const handle h = s.play(aSound, 1.0f, 0.0f, true);
        EXPECT(h != 0, "play failed");
        s.setPanAbsolute(h, aLeft, aRight);
        s.setVolume(h, 1.0f);
        s.setLoopPoint(h, seconds(aIn, rate));
        s.setLoopEndPoint(h, seconds(aOut, rate));
        s.setLooping(h, true);
        s.setLoopGap(h, aGap);
        return h;
    }

    SoLoud::AudioSourceInstance *voice(handle aHandle)
    {
        const int i = s.getVoiceFromHandle_internal(aHandle);
        return i < 0 ? nullptr : s.mVoice[i];
    }

    std::vector<float> mix(unsigned int aFrames, unsigned int aStep = 512)
    {
        std::vector<float> out((size_t)aFrames * channels, 0.0f);
        for (unsigned int done = 0; done < aFrames;)
        {
            const unsigned int n = std::min(aStep, aFrames - done);
            s.mix(out.data() + (size_t)done * channels, n);
            done += n;
        }
        return out;
    }

    int anchorState(handle aHandle, double *aFrame = nullptr,
                    double *aTime = nullptr)
    {
        double v[SoLoud::PLAYBACK_ANCHOR_VALUES];
        int state = -1;
        SoLoud::time engineTime = -1;
        EXPECT(s.getPlaybackAnchors(&aHandle, 1, &engineTime, v, &state) ==
                   SoLoud::SO_NO_ERROR, "getPlaybackAnchors failed");
        if (aFrame) *aFrame = v[0];
        if (aTime) *aTime = v[1];
        return state;
    }

    unsigned int channels;
    Soloud s;
    std::vector<std::unique_ptr<SoLoud::Wav>> wavs;
};

// aCount outputs of a loop [aIn, aOut) with a gap, from source frame aFirst,
// after aLead frames of silence still to play before it wraps to aIn (when
// aLead is not negative, aFirst is ignored).
std::vector<long long> loopPattern(size_t aCount, long long aFirst,
                                   long long aIn, long long aOut,
                                   long long aGap, long long aLead = -1)
{
    std::vector<long long> out;
    long long frame = aFirst;
    if (aLead >= 0)
    {
        for (long long i = 0; i < aLead && out.size() < aCount; i++)
            out.push_back(kSilence);
        frame = aIn;
    }
    while (out.size() < aCount)
    {
        if (frame < aOut)
        {
            out.push_back(frame++);
            continue;
        }
        for (long long i = 0; i < aGap && out.size() < aCount; i++)
            out.push_back(kSilence);
        frame = aIn;
    }
    return out;
}

void expectFrames(const std::string &aName, const std::vector<float> &aOut,
                  const std::vector<long long> &aExpected,
                  unsigned int aChannels = 1, unsigned int aChannel = 0,
                  float aSign = 1.0f)
{
    EXPECT(aOut.size() / aChannels == aExpected.size(),
           "%s: %zu outputs, expected %zu", aName.c_str(),
           aOut.size() / aChannels, aExpected.size());
    int reported = 0;
    for (size_t i = 0; i < aExpected.size() && i * aChannels < aOut.size(); i++)
    {
        const float got = aOut[i * aChannels + aChannel];
        const float want = aExpected[i] == kSilence
            ? 0.0f : aSign * rampValue(aExpected[i]);
        ++gAssertions;
        if (got != want)
        {
            ++gFailures;
            if (reported++ < 4)
                std::fprintf(stderr, "  FAIL %s: output %zu is frame %.3f, "
                             "expected %lld (-1 is silence)\n", aName.c_str(),
                             i, aSign * got / kRamp - 1.0, aExpected[i]);
        }
    }
}

// ---- Tests -------------------------------------------------------------------

// Markers up to OUT, exactly the gap in zeros, then IN, for gaps shorter and
// longer than a source block, OUT on and off block boundaries, and mix calls
// of many sizes.
void testExactGap()
{
    std::printf("Test: exact frames, exact silence, then the loop start\n");
    const long long gaps[] = {1, 7, 511, 512, 513, 1000, 4800, 12345};
    const long long regions[][2] = {
        {0, 512}, {100, 700}, {100, 1024}, {3, 5}, {250, 1500}, {0, 1}};
    const unsigned int steps[] = {512, 64, 333, 1, 2000};
    for (const auto &r : regions)
        for (long long gap : gaps)
            for (unsigned int step : steps)
            {
                if (step == 1 && gap > 1000)
                    continue;
                World w;
                const handle h = w.play(w.wav(2000), r[0], r[1], seconds(gap));
                w.s.setPause(h, false);
                const size_t n = (size_t)(r[1] + 3 * gap + 2 * (r[1] - r[0]) + 100);
                expectFrames("loop " + std::to_string(r[0]) + ".." +
                                 std::to_string(r[1]) + " gap " +
                                 std::to_string(gap) + " mix " +
                                 std::to_string(step),
                             w.mix((unsigned int)n, step),
                             loopPattern(n, 0, r[0], r[1], gap));
            }
}

// The longest gap, 5 s, to the frame.
void testLongestGap()
{
    std::printf("Test: a 5 s gap lasts 240000 frames\n");
    World w;
    const handle h = w.play(w.wav(2000), 100, 900, 5.0);
    w.s.setPause(h, false);
    const unsigned int n = 900 + 240000 + 800 + 50;
    expectFrames("5 s", w.mix(n), loopPattern(n, 0, 100, 900, 240000));
}

// A gap of zero, never set or set, mixes as before the gap existed, and no
// gap state is ever touched.
void testZeroGap()
{
    std::printf("Test: a zero gap wraps at once\n");
    for (int c = 0; c < 3; c++)
    {
        World w;
        const handle h = w.play(w.wav(2000), 100, 700, c == 1 ? 1.0 : 0.0);
        if (c == 1) // set, then cleared again before it plays
            w.s.setLoopGap(h, 0);
        if (c == 2) // less than half a source frame rounds to no gap
            w.s.setLoopGap(h, 0.4 / kRate);
        w.s.setPause(h, false);
        expectFrames("zero gap", w.mix(5000), loopPattern(5000, 0, 100, 700, 0));
        EXPECT(w.voice(h)->mLoopGapFramesLeft == -1, "a gap ran");
        EXPECT(w.s.getLoopCount(h) >= 7, "loop count %u", w.s.getLoopCount(h));
    }
}

// Without an OUT the gap follows the sound's natural end.
void testNaturalEnd()
{
    std::printf("Test: the gap after the sound's natural end\n");
    for (long long length : {600LL, 512LL, 1024LL, 1337LL})
    {
        World w;
        const handle h = w.play(w.wav((unsigned int)length), 50, 0, seconds(900));
        w.s.setPause(h, false);
        expectFrames("natural end", w.mix(8000, 777),
                     loopPattern(8000, 0, 50, length, 900));
        EXPECT(w.s.isValidVoiceHandle(h), "the looping voice ended");
    }
}

void testStereo()
{
    std::printf("Test: every channel is silent in the gap\n");
    World w(2);
    const handle h = w.play(w.wav(2000, (float)kRate, 2), 100, 700, seconds(800));
    w.s.setPause(h, false);
    const std::vector<float> out = w.mix(6000, 333);
    const std::vector<long long> want = loopPattern(6000, 0, 100, 700, 800);
    expectFrames("left", out, want, 2, 0);
    expectFrames("right", out, want, 2, 1, -1.0f);
}

// The gap is real time: source rate and play speed do not change its length.
void testRateAndSpeed()
{
    std::printf("Test: the gap is real time at any rate and speed\n");
    struct Case { float rate; float speed; };
    for (const Case c : {Case{24000, 1.0f}, Case{48000, 2.0f}, Case{48000, 0.5f},
                         Case{44100, 1.0f}, Case{44100, 1.37f}, Case{96000, 0.75f}})
    {
        World w;
        const handle h = w.play(w.wav(4000, c.rate), 500, 3000, 0.25);
        w.s.setRelativePlaySpeed(h, c.speed);
        w.s.setPause(h, false);
        const std::vector<float> out = w.mix(60000);
        // Longest run of zeros between two sounds, in outputs.
        std::vector<long long> runs;
        long long run = 0;
        for (float v : out)
        {
            if (v == 0.0f) { run++; continue; }
            if (run) runs.push_back(run);
            run = 0;
        }
        EXPECT(runs.size() >= 2, "rate %.0f speed %.2f: %zu gaps", c.rate,
               c.speed, runs.size());
        for (long long r : runs)
            // Half a source frame of rounding and one output of phase.
            EXPECT(std::llabs(r - 12000) <= 1 + (long long)std::ceil(
                       0.5 * kRate / (c.rate * c.speed)),
                   "rate %.0f speed %.2f: %lld silent outputs, expected 12000",
                   c.rate, c.speed, r);
    }
}

// The setter's range, and that a bad value cannot hang or break a voice.
void testSetterRange()
{
    std::printf("Test: the setter clamps to 0..5 s\n");
    World w;
    const handle h = w.play(w.wav(2000), 100, 700, 0);
    const double inf = std::numeric_limits<double>::infinity();
    const double cases[][2] = {{1.25, 1.25}, {-1, 0}, {5, 5}, {5.001, 5},
                               {1e300, 5}, {inf, 5}, {-inf, 0},
                               {std::nan(""), 0}, {-0.0, 0}};
    for (const auto &c : cases)
    {
        w.s.setLoopGap(h, c[0]);
        EXPECT(w.voice(h)->mLoopGap == c[1], "gap %f became %f, expected %f",
               c[0], w.voice(h)->mLoopGap, c[1]);
    }
}

// Pausing holds the gap wherever it is; resuming plays the rest of it.
void testPauseHolds()
{
    std::printf("Test: pause holds the gap\n");
    World w;
    const handle h = w.play(w.wav(2000), 100, 600, seconds(2000));
    w.s.setPause(h, false);
    std::vector<float> out = w.mix(1500); // 900 frames into the gap
    const long long left = w.voice(h)->mLoopGapFramesLeft;
    const double position = w.s.getStreamPosition(h);
    EXPECT(left > 0, "no gap is running");
    w.s.setPause(h, true);
    for (float v : w.mix(9000))
        EXPECT(v == 0.0f, "a paused voice is heard");
    EXPECT(w.voice(h)->mLoopGapFramesLeft == left, "the gap ran while paused");
    EXPECT(w.s.getStreamPosition(h) == position, "the position ran while paused");
    w.s.setPause(h, false);
    const std::vector<float> rest = w.mix(4500);
    out.insert(out.end(), rest.begin(), rest.end());
    expectFrames("pause in the gap", out, loopPattern(6000, 0, 100, 600, 2000));
}

// A seek in the gap plays from its target, and the next gap is whole again.
void testSeekClears()
{
    std::printf("Test: seek drops the gap\n");
    for (long long target : {300LL, 100LL, 0LL, 599LL})
        for (unsigned int before : {1024u, 1300u, 2048u})
        {
            World w;
            const handle h = w.play(w.wav(2000), 100, 600, seconds(3000));
            w.s.setPause(h, false);
            w.mix(before);
            EXPECT(w.voice(h)->mLoopGapFramesLeft > 0, "no gap is running");
            EXPECT(w.s.seek(h, seconds(target)) == SoLoud::SO_NO_ERROR,
                   "seek failed");
            EXPECT(w.voice(h)->mLoopGapFramesLeft == -1 &&
                       w.voice(h)->mLoopGapFramesRead == 0,
                   "seek kept the gap");
            EXPECT(std::fabs(w.s.getStreamPosition(h) - seconds(target)) < 1e-6,
                   "position %f after the seek", w.s.getStreamPosition(h));
            const std::vector<float> out = w.mix(9000);
            // Silence already decoded before the seek may still be heard.
            size_t lead = 0;
            while (lead < out.size() && out[lead] == 0.0f)
                lead++;
            EXPECT(lead <= kBlock, "seek to %lld: %zu silent frames first",
                   target, lead);
            expectFrames("after a seek to " + std::to_string(target),
                         std::vector<float>(out.begin() + lead, out.end()),
                         loopPattern(out.size() - lead, target, 100, 600, 3000));
        }
}

// A seek to or past OUT is at the loop end: the gap plays in full, then IN.
void testSeekPastEnd()
{
    std::printf("Test: a seek past the loop end starts a whole gap\n");
    for (long long target : {600LL, 900LL})
    {
        World w;
        const handle h = w.play(w.wav(2000), 100, 600, seconds(1500));
        EXPECT(w.s.seek(h, seconds(target)) == SoLoud::SO_NO_ERROR, "seek failed");
        w.s.setPause(h, false);
        expectFrames("seek past the end", w.mix(6000),
                     loopPattern(6000, 0, 100, 600, 1500, 1500));
    }
}

// Looping switched off in the gap: the sound goes on from OUT to its end, at
// the position of the frame it plays.
void testLoopOffClears()
{
    std::printf("Test: switching looping off drops the gap\n");
    World w;
    const handle h = w.play(w.wav(3000), 100, 600, seconds(5000));
    w.s.setPause(h, false);
    w.mix(2048);
    EXPECT(w.voice(h)->mLoopGapFramesLeft > 0, "no gap is running");
    w.s.setLooping(h, false);
    EXPECT(w.voice(h)->mLoopGapFramesLeft == -1, "the gap goes on");
    const double position = w.s.getStreamPosition(h) * kRate;
    EXPECT(position <= 600.5 && position >= 600.5 - 1.0 - kBlock,
           "position is frame %.2f, expected OUT", position);
    const std::vector<float> out = w.mix(4000);
    size_t lead = 0;
    while (lead < out.size() && out[lead] == 0.0f)
        lead++;
    EXPECT(lead <= kBlock, "%zu silent frames first", lead);
    std::vector<long long> want;
    for (long long f = 600; want.size() < out.size() - lead; f++)
        want.push_back(f < 3000 ? f : kSilence);
    expectFrames("past OUT", std::vector<float>(out.begin() + lead, out.end()),
                 want);
    EXPECT(!w.s.isValidVoiceHandle(h), "the voice did not end");
}

// Changes while a gap runs: a new gap length applies from the next gap, zero
// ends this one, and a moved region does not restart or skip it.
void testChangesInGap()
{
    std::printf("Test: changes while the gap runs\n");
    {
        World w;
        const handle h = w.play(w.wav(2000), 100, 600, seconds(2000));
        w.s.setPause(h, false);
        std::vector<float> out = w.mix(1024);
        w.s.setLoopGap(h, seconds(300));
        const std::vector<float> rest = w.mix(5000);
        out.insert(out.end(), rest.begin(), rest.end());
        std::vector<long long> want = loopPattern(2600, 0, 100, 600, 2000);
        const std::vector<long long> later =
            loopPattern(6024 - 2600, 100, 100, 600, 300);
        want.insert(want.end(), later.begin(), later.end());
        expectFrames("new length", out, want);
    }
    {
        World w;
        const handle h = w.play(w.wav(2000), 100, 600, 5.0);
        w.s.setPause(h, false);
        w.mix(1024);
        w.s.setLoopGap(h, 0);
        const std::vector<float> out = w.mix(5000);
        size_t lead = 0;
        while (lead < out.size() && out[lead] == 0.0f)
            lead++;
        EXPECT(lead <= kBlock, "gap 0 left %zu silent frames", lead);
        expectFrames("gap 0", std::vector<float>(out.begin() + lead, out.end()),
                     loopPattern(out.size() - lead, 100, 100, 600, 0));
    }
    {
        // OUT moves past the cursor: the gap still runs out, then the new IN.
        World w;
        const handle h = w.play(w.wav(2000), 100, 600, seconds(2000));
        w.s.setPause(h, false);
        std::vector<float> out = w.mix(1024);
        w.s.setLoopEndPoint(h, seconds(900));
        w.s.setLoopPoint(h, seconds(400));
        const std::vector<float> rest = w.mix(5000);
        out.insert(out.end(), rest.begin(), rest.end());
        std::vector<long long> want = loopPattern(2600, 0, 100, 600, 2000);
        const std::vector<long long> later =
            loopPattern(6024 - 2600, 400, 400, 900, 2000);
        want.insert(want.end(), later.begin(), later.end());
        expectFrames("moved region", out, want);
    }
}

// Two layers in a group: one call sets both, and both fall silent and return
// on the same frame, loop after loop.
void testGroupLayers()
{
    std::printf("Test: grouped layers keep together\n");
    World w(2);
    const handle a = w.play(w.wav(2000), 200, 1000, 0, 1.0f, 0.0f);
    const handle b = w.play(w.wav(2000), 200, 1000, 0, 0.0f, 1.0f);
    const handle other = w.play(w.wav(2000), 200, 1000, 0, 0.0f, 0.0f);
    const handle group = w.s.createVoiceGroup();
    w.s.addVoiceToGroup(group, a);
    w.s.addVoiceToGroup(group, b);
    w.s.setLoopGap(group, seconds(1234));
    EXPECT(w.voice(a)->mLoopGap == seconds(1234) &&
               w.voice(b)->mLoopGap == seconds(1234),
           "the group call missed a voice");
    EXPECT(w.voice(other)->mLoopGap == 0, "a voice outside the group changed");
    w.s.setPause(group, false);
    const std::vector<float> out = w.mix(40000, 700);
    const std::vector<long long> want = loopPattern(40000, 0, 200, 1000, 1234);
    expectFrames("layer a", out, want, 2, 0);
    expectFrames("layer b", out, want, 2, 1);

    // An ended voice in the group, an ended voice and a destroyed group.
    w.s.stop(a);
    w.s.setLoopGap(group, 1.0);
    EXPECT(w.voice(b)->mLoopGap == 1.0, "a stale member blocked the group");
    w.s.setLoopGap(a, 2.0);
    w.s.setLoopGap(0, 2.0);
    w.s.destroyVoiceGroup(group);
    w.s.setLoopGap(group, 3.0);
    EXPECT(w.voice(b)->mLoopGap == 1.0 && w.voice(other)->mLoopGap == 0,
           "a stale handle changed a voice");

    // A new voice in a used slot starts without a gap.
    w.s.stopAll();
    const handle fresh = w.s.play(*w.wavs[0], 1.0f, 0.0f, true);
    EXPECT(w.voice(fresh)->mLoopGap == 0 &&
               w.voice(fresh)->mLoopGapFramesLeft == -1,
           "a new voice inherited a gap");
}

// The position runs on past OUT through the gap and returns to IN with the
// wrap, which counts the loop.
void testPositionAndCount()
{
    std::printf("Test: position and loop count\n");
    World w;
    const handle h = w.play(w.wav(2000), 100, 600, seconds(4000));
    w.s.setPause(h, false);
    for (unsigned int done = 256; done <= 4096; done += 256)
    {
        w.mix(256);
        const double frame = w.s.getStreamPosition(h) * kRate;
        EXPECT(std::fabs(frame - done) < 0.01,
               "after %u frames the position is frame %.3f", done, frame);
        EXPECT(w.s.getLoopCount(h) == 0, "the loop counted before the gap ended");
    }
    w.mix(1024); // 5120: the wrap is at 4600
    EXPECT(w.s.getLoopCount(h) == 1, "loop count %u", w.s.getLoopCount(h));

    // A wrap is read with its block, so right after it the position is up to
    // a block off what is heard, either way, with a gap as without one.
    for (long long gap : {0LL, 4000LL})
        for (unsigned int step : {64u, 256u, 512u})
        {
            World v;
            const handle g = v.play(v.wav(2000), 100, 600, seconds(gap));
            v.s.setPause(g, false);
            const long long total = 2 * (600 + gap) + 400;
            const std::vector<long long> want =
                loopPattern((size_t)total + 1024, 0, 100, 600, gap);
            double worst = 0;
            for (long long done = step; done <= total; done += step)
            {
                v.mix(step);
                if (want[(size_t)done] == kSilence)
                    continue;
                const double off = v.s.getStreamPosition(g) * kRate -
                                   (double)want[(size_t)done];
                // Already wrapped, or not yet, around the join.
                worst = std::max(worst, std::min(std::fabs(off),
                                                 std::fabs(off + 500)));
            }
            EXPECT(worst <= kBlock + 0.01, "gap %lld step %u: %.1f frames off",
                   gap, step, worst);
        }
}

// Anchors: exact before the gap and after the wrap, inexact in between, and
// an exact one always names the frame that is heard.
void testAnchors()
{
    std::printf("Test: playback anchors around the gap\n");
    const long long in = 100, out = 3000, gap = 5000, total = 30000;
    World w;
    const handle h = w.play(w.wav(6000), in, out, seconds(gap));
    EXPECT(w.anchorState(h) == SoLoud::PLAYBACK_ANCHOR_PAUSED, "not paused");
    w.s.setPause(h, false);
    const std::vector<long long> want =
        loopPattern((size_t)total + 4096, 0, in, out, gap);
    int exact = 0, inexact = 0;
    for (long long done = 0; done < total;)
    {
        double frame = -1, time = -1;
        const int state = w.anchorState(h, &frame, &time);
        const long long at = std::llround(time * kRate);
        if (state == SoLoud::PLAYBACK_ANCHOR_OK)
        {
            exact++;
            EXPECT(at >= done && at < done + 4096 &&
                       want[(size_t)at] == std::llround(frame),
                   "at %lld: frame %.2f at output %lld, heard %lld", done,
                   frame, at, want[(size_t)at]);
        }
        else
        {
            inexact++;
            EXPECT(state == SoLoud::PLAYBACK_ANCHOR_INEXACT && std::isnan(frame),
                   "at %lld: state %d", done, state);
            // Only in the silence, or with it inside the block being read.
            bool silent = false;
            for (long long i = done; i < done + kBlock + 1; i++)
                silent = silent || want[(size_t)i] == kSilence;
            EXPECT(silent, "at %lld: inexact away from the gap", done);
        }
        // A whole block inside the gap must never be exact.
        bool allSilent = true;
        for (long long i = done; i < done + 2 * kBlock; i++)
            allSilent = allSilent && want[(size_t)i] == kSilence;
        EXPECT(!allSilent || state == SoLoud::PLAYBACK_ANCHOR_INEXACT,
               "at %lld: exact inside the gap", done);
        w.mix(173);
        done += 173;
    }
    EXPECT(exact > 40 && inexact > 60, "%d exact, %d inexact", exact, inexact);

    // Without a gap every anchor of the same loop stays exact.
    w.s.setLoopGap(h, 0);
    w.mix(1024);
    for (int i = 0; i < 100; i++)
    {
        EXPECT(w.anchorState(h) == SoLoud::PLAYBACK_ANCHOR_OK,
               "inexact without a gap");
        w.mix(173);
    }
}

// Rolling back to a checkpoint at the start, middle and end of a gap and
// mixing again gives the same output, and the same state after it.
void testCheckpoint(double aFade = 0)
{
    std::printf("Test: checkpoints carry a running gap%s\n",
                aFade > 0 ? " and loop fade" : "");
    const unsigned int quantum = 512;
    for (unsigned int back = 1; back <= 5; back++)
        for (unsigned int at = 8; at <= 24; at++)
        {
            World w(1, true);
            EXPECT(w.s.isRenderAheadEnabled(), "no render-ahead");
            const handle h = w.play(w.wav(2000), 100, 700, seconds(3100));
            w.s.setLoopFadeTime(h, aFade);
            w.s.setPause(h, false);
            std::vector<std::vector<float>> first;
            std::vector<double> times;
            for (unsigned int q = 0; q < at; q++)
            {
                times.push_back(w.s.getEngineTime());
                first.push_back(w.mix(quantum));
            }
            const long long left = w.voice(h)->mLoopGapFramesLeft;
            const long long read = w.voice(h)->mLoopGapFramesRead;
            const auto fadeOutEnd = w.voice(h)->mLoopFadeOutEnd;
            const auto fadeOutFrames = w.voice(h)->mLoopFadeOutFrames;
            const auto fadeInStart = w.voice(h)->mLoopFadeInStart;
            const auto fadeInFrames = w.voice(h)->mLoopFadeInFrames;
            const double position = w.s.getStreamPosition(h);
            const int pool =
                w.s.findCheckpointAtOrBefore_internal(times[at - back]);
            EXPECT(pool >= 0 && w.s.mCheckpointPool[pool].mTime ==
                                    times[at - back] &&
                       w.s.restoreMixCheckpoint_internal(pool),
                   "no rollback by %u at %u", back, at);
            for (unsigned int q = at - back; q < at; q++)
                EXPECT(w.mix(quantum) == first[q],
                       "quantum %u differs after a rollback by %u at %u", q,
                       back, at);
            EXPECT(w.voice(h)->mLoopGapFramesLeft == left &&
                       w.voice(h)->mLoopGapFramesRead == read &&
                       w.voice(h)->mLoopFadeOutEnd == fadeOutEnd &&
                       w.voice(h)->mLoopFadeOutFrames == fadeOutFrames &&
                       w.voice(h)->mLoopFadeInStart == fadeInStart &&
                       w.voice(h)->mLoopFadeInFrames == fadeInFrames &&
                       w.s.getStreamPosition(h) == position,
                   "state differs after a rollback by %u at %u", back, at);
        }
}

// setLoopGap is not journaled: a rollback must not bring the old value back.
void testRollbackKeepsSetter()
{
    std::printf("Test: rollbacks keep a changed gap\n");
    World w(1, true);
    const handle h = w.play(w.wav(2000), 100, 700, 0);
    w.s.setPause(h, false);
    w.s.renderRingTopUp_internal();
    w.s.setLoopGap(h, 1.5);
    const double playhead = w.s.getPlayheadTime(); // takes the audio mutex
    w.s.lockAudioMutex_internal();
    const int c = w.s.retroactiveBegin_internal(playhead);
    if (c >= 0)
        w.s.retroactiveEnd_internal(c);
    w.s.unlockAudioMutex_internal();
    EXPECT(w.voice(h)->mLoopGap == 1.5, "the rollback undid setLoopGap (%f)",
           w.voice(h)->mLoopGap);
}

// A source that has ended and reads nothing must not hang the mixer, with or
// without a gap.
class EmptyInstance final : public SoLoud::AudioSourceInstance {
public:
    unsigned int getAudio(float *, unsigned int, unsigned int) override { return 0; }
    bool hasEnded() override { return true; }
    SoLoud::result seek(SoLoud::time, float *, unsigned int) override
    {
        mStreamPosition = 0;
        return SoLoud::SO_NO_ERROR;
    }
};
class EmptySource final : public SoLoud::AudioSource {
public:
    EmptySource() { mBaseSamplerate = (float)kRate; mChannels = 1; }
    SoLoud::AudioSourceInstance *createInstance() override
    {
        return new EmptyInstance();
    }
};

void testEmptySource()
{
    std::printf("Test: an empty source does not hang\n");
    World w;
    EmptySource empty;
    for (double gap : {0.0, seconds(1), seconds(10), 1.0})
    {
        const handle h = w.play(empty, 0, 0, gap);
        w.s.setPause(h, false);
        for (float v : w.mix(4096))
            EXPECT(v == 0.0f, "an empty source is heard");
        w.s.stop(h);
    }
}

// A region fade must finish into the gap and resume from silence after it,
// rather than losing the fade-in state while the gap wraps the source.
void testGapWithLoopFade()
{
    std::printf("Test: loop fades surround an exact silent gap\n");
    World w;
    constexpr long long start = 100, end = 300, gap = 37, fade = 32;
    const handle h = w.play(w.wav(1000), start, end, seconds(gap));
    w.s.setLoopFadeTime(h, seconds(fade));
    constexpr unsigned int count = 1200;
    std::vector<float> out(count, -1.0f);
    EXPECT(w.s.readSourceSamples_internal(w.voice(h), out.data(), count, count)
               == count, "the loop reader should fill the block");
    const auto frames = loopPattern(count, 0, start, end, gap);
    int reported = 0;
    for (unsigned int i = 0; i < count; ++i)
    {
        const long long frame = frames[i];
        float want = frame == kSilence ? 0.0f : rampValue(frame);
        if (frame >= end - fade)
            want *= (float)(end - frame) / (float)(fade + 1);
        if (i >= end + gap && frame >= start && frame < start + fade)
            want *= (float)(frame - start + 1) / (float)(fade + 1);
        ++gAssertions;
        if (out[i] != want)
        {
            ++gFailures;
            if (reported++ < 4)
                std::fprintf(stderr, "  FAIL gap+fade at %u (frame %lld): "
                             "%.9g, expected %.9g\n", i, frame, out[i], want);
        }
    }
}

class WaitingInstance final : public SoLoud::AudioSourceInstance {
public:
    WaitingInstance() { mWaitsForData = true; }
    unsigned int getAudio(float *, unsigned int, unsigned int) override { return 0; }
    bool hasEnded() override { return false; }
    SoLoud::result seek(SoLoud::time, float *, unsigned int) override
    {
        ++seeks;
        return SoLoud::SO_NO_ERROR;
    }
    int seeks = 0;
};
class WaitingSource final : public SoLoud::AudioSource {
public:
    WaitingSource() { mBaseSamplerate = (float)kRate; mChannels = 1; }
    SoLoud::AudioSourceInstance *createInstance() override
    {
        return new WaitingInstance();
    }
};

// A looping pull stream awaiting data has not reached its end. A configured
// gap must not turn starvation into silence followed by an unwanted seek.
void testWaitingStreamDoesNotStartGap()
{
    std::printf("Test: waiting streams keep their cursor with a loop gap\n");
    World w;
    WaitingSource source;
    const handle h = w.play(source, 100, 300, seconds(37));
    auto *voice = static_cast<WaitingInstance *>(w.voice(h));
    std::vector<float> out(512, -1.0f);
    EXPECT(w.s.readSourceSamples_internal(voice, out.data(), 512, 512) == 0,
           "waiting for data must not count loop-gap silence as read");
    EXPECT(voice->seeks == 0 && voice->mLoopGapFramesLeft == -1,
           "waiting for data started a gap or sought: %d seeks, %lld left",
           voice->seeks, voice->mLoopGapFramesLeft);
    w.s.stop(h);
}

} // namespace

int main()
{
    testExactGap();
    testLongestGap();
    testZeroGap();
    testNaturalEnd();
    testStereo();
    testRateAndSpeed();
    testSetterRange();
    testPauseHolds();
    testSeekClears();
    testSeekPastEnd();
    testLoopOffClears();
    testChangesInGap();
    testGroupLayers();
    testPositionAndCount();
    testAnchors();
    testCheckpoint();
    testCheckpoint(seconds(24));
    testRollbackKeepsSetter();
    testEmptySource();
    testGapWithLoopFade();
    testWaitingStreamDoesNotStartGap();

    std::printf("\n%d assertions, %d failures\n", gAssertions, gFailures);
    std::printf(gFailures ? "FAIL\n" : "PASS\n");
    return gFailures ? 1 : 0;
}
