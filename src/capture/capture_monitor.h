#ifndef CAPTURE_MONITOR_H
#define CAPTURE_MONITOR_H

#include "../device_lifecycle_test_hooks.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

/// Live monitoring: the microphone, played back on the output device.
///
/// The input callback of the running take push()es its audio, after the input
/// gain; the output callback mixes it in with mixInto(), after every tap, so
/// it reaches the device and nothing else: not the take's files, the mixer
/// output stream, the render-ahead ring or the analyzers.
///
/// Monitoring through a loudspeaker feeds back, so it is off unless it was
/// allowed for the output in use. Permission names a route generation, and
/// revoke() ends that generation: whatever replaces, stops or reroutes the
/// output, or pauses or ends the take, revokes, and the app has to allow the
/// new generation once it has looked at the new output. While such a change is
/// under way (hold(), OutputReplacement) nothing can be allowed, and the step
/// that ends it also ends the generations seen meanwhile.
///
/// All state is process-wide and never destroyed, so no callback, however
/// late, can reach freed memory. Header-only, for every list of sources to
/// stay as it is.
class CaptureMonitor
{
public:
    static constexpr float kMaxVolume = 2.0f;
    /// Frames the ring holds. A power of two.
    static constexpr uint32_t kCapacity = 65536;

    struct State
    {
        uint64_t generation;
        bool enabled;
        float volume;
        /// Output::deviceId of the output [generation] applies to. 0 while the
        /// output is changing or anything else holds the permission back, when
        /// no output is open, and when it is not the one that was adopted. May
        /// be a removed device: getCaptureMonitorState() checks for that.
        uint32_t outputDeviceId;
    };

    /// Takes no lock. Outputs are only adopted under a hold, and starting and
    /// ending one each start a new generation. enable() sets the volume before
    /// it turns monitoring on, which starts a new epoch. So with the whole word
    /// the same before and after, the device and the volume read in between
    /// belong to it.
    static State state() noexcept
    {
        uint64_t word = sState.load();
        for (;;)
        {
            const uint32_t deviceId =
                (word & kHeldMask) == 0 ? adoptedDeviceId() : 0;
            const float volume = sVolume.load();
            SOLOUD_TEST_BARRIER(captureMonitorStateRead);
            const uint64_t after = sState.load();
            if (word == after)
                return {generationOf(after), isEnabled(after), volume,
                        deviceId};
            word = after;
        }
    }

    /// Mutes, makes all buffered audio unplayable and starts a new generation,
    /// which it returns. Any thread, also one that must not wait: takes no
    /// lock, allocates nothing and touches no engine.
    static uint64_t revoke() noexcept
    {
        return advance([](uint64_t held) { return held; });
    }

    /// Mutes within the generation and makes all buffered audio unplayable.
    static void mute() noexcept
    {
        uint64_t word = sState.load();
        while (isEnabled(word) &&
               !sState.compare_exchange_weak(word, nextEpoch(word)))
        {
        }
    }

    /// Reasons nothing can be allowed for now.
    enum Hold : uint64_t
    {
        kCapturePaused = 1,
        kInterrupted = 2,
        kRerouting = 4
    };

    /// Revokes, and refuses to allow anything until release().
    static void hold(Hold reason) noexcept
    {
        advance([reason](uint64_t held)
                { return held | (uint64_t{reason} << kHoldShift); });
    }

    /// Ends the hold and starts a new generation, in one step: at no moment
    /// can a generation read during the hold be allowed.
    static void release(Hold reason) noexcept
    {
        advance([reason](uint64_t held)
                { return held & ~(uint64_t{reason} << kHoldShift); });
        SOLOUD_TEST_BARRIER(captureMonitorReleased);
    }

    static bool isValidVolume(float volume) noexcept
    {
        return isFinite(volume) && volume >= 0.0f && volume <= kMaxVolume;
    }

    /// Turns monitoring off, whatever [volume] is. False if [volume] is not
    /// valid, and then the volume stays as it was.
    static bool disable(float volume)
    {
        std::lock_guard<std::mutex> lock(sSetterMutex);
        mute();
        SOLOUD_TEST_BARRIER(captureMonitorMuted);
        if (!isValidVolume(volume))
            return false;
        sVolume.store(volume);
        return true;
    }

    enum class Allowed
    {
        yes,
        /// The generation is over, or an output or the take is changing.
        over,
        /// Nothing would tell if this output moved to other hardware.
        unknownOutput,
        /// The ring is too small for these two devices' rates and periods.
        unsupportedFormat
    };

    /// Turns monitoring on, or changes its volume while it is on. Changes
    /// nothing unless it returns yes. A revoke() during this call always wins.
    /// [volume] must be valid.
    static Allowed enable(float volume, uint64_t expectedGeneration)
    {
        // Only for the volume and the state to change together. revoke() never
        // takes it.
        std::lock_guard<std::mutex> lock(sSetterMutex);
        const float previousVolume = sVolume.load();
        uint64_t word = sState.load();
        Allowed result = Allowed::over;
        // Every change below is made before it revokes, so one that these
        // checks miss makes the exchange fail.
        while (generationOf(word) == expectedGeneration &&
               (word & kHeldMask) == 0)
        {
            if (!sOutputKnown.load())
            {
                result = Allowed::unknownOutput;
                break;
            }
            if (sSeenFirst.load() != sAdoptedFirst.load() ||
                sSeenSecond.load() != sAdoptedSecond.load())
                break;
            if (!fits())
            {
                result = Allowed::unsupportedFormat;
                break;
            }
            // Before the state, so that it never starts at the old volume.
            sVolume.store(volume);
            const uint64_t next =
                isEnabled(word) ? word : (nextEpoch(word) | kEnabled);
            if (sState.compare_exchange_strong(word, next))
                return Allowed::yes;
        }
        sVolume.store(previousVolume);
        return result;
    }

    /// Held while the output device is replaced, stopped or closed: revokes at
    /// once, and nothing can be allowed until it is over. A generation read
    /// meanwhile ends in the same step.
    class OutputReplacement
    {
    public:
        OutputReplacement() noexcept
        {
            advance([](uint64_t held) { return held + kOneReplacement; });
        }
        ~OutputReplacement()
        {
            advance([](uint64_t held) { return held - kOneReplacement; });
            SOLOUD_TEST_BARRIER(captureMonitorReleased);
        }
        OutputReplacement(const OutputReplacement &) = delete;
        OutputReplacement &operator=(const OutputReplacement &) = delete;
    };

    struct Output
    {
        /// What the operating system's output is known by: two of its handles.
        uintptr_t first;
        uintptr_t second;
        /// Whether those handles, or a notification, tell when the output
        /// moves to other hardware. Monitoring is refused without.
        bool known;
        /// The rate mixInto() is called at for this output.
        uint32_t sampleRate;
        /// The most frames it asks for at a time, in [sampleRate].
        uint32_t period;
        /// CoreAudio's AudioObjectID on macOS, 0 everywhere else. Only for
        /// state() to report: nothing is allowed or refused by it.
        uint32_t deviceId = 0;
    };

    /// [output] is the one the next generation will be allowed for. Call only
    /// while an OutputReplacement or a hold is in force.
    static void adoptOutput(const Output &output) noexcept
    {
        sOutputKnown.store(output.known);
        sOutputRate.store(output.sampleRate);
        sOutputPeriod.store(output.period);
        sAdoptedFirst.store(output.first);
        sAdoptedSecond.store(output.second);
        sSeenFirst.store(output.first);
        sSeenSecond.store(output.second);
        sAdoptedDeviceId.store(output.deviceId);
    }

    /// The output is closed, or about to be: state() reports no device until
    /// the next one is adopted. Needs no hold: it only takes the device away.
    /// Changes nothing about what is allowed.
    static void forgetOutputDevice() noexcept { sAdoptedDeviceId.store(0); }

    /// Revokes if the output is no longer the one seen before: some back ends
    /// move a running device to another output and only report it afterwards.
    /// Nothing can be allowed until the new one is adopted. Call from the
    /// output callback before mixInto().
    static void checkOutput(uintptr_t first, uintptr_t second) noexcept
    {
        if (sSeenFirst.load(std::memory_order_relaxed) == first &&
            sSeenSecond.load(std::memory_order_relaxed) == second)
            return;
        sSeenFirst.store(first);
        sSeenSecond.store(second);
        revoke();
    }

    /// The input the next take reads: its callbacks get [block] frames at a
    /// time, put together from hardware periods of [period] frames.
    static void setInput(uint32_t sampleRate, uint32_t block,
                         uint32_t period, bool multitrack = false) noexcept
    {
        sMultitrack.store(multitrack);
        const uint32_t more = block > period ? block : period;
        const uint32_t less = block > period ? period : block;
        sInputRate.store(sampleRate);
        // Blocks that do not line up with periods can be a period later still.
        sInputLate.store(less == 0 || more % less == 0 ? more : more + less);
        sInputSkip.store(more + less);
    }

    /// What push() needs. Read it before anything else is done with the input,
    /// so that audio which waited somewhere never counts as allowed later.
    static bool isPermitActive(uint64_t permit) noexcept
    {
        return isEnabled(permit) && sState.load(std::memory_order_relaxed) == permit;
    }

    static uint64_t permission() noexcept { return sState.load(); }

    /// Input callback only. Never waits. Drops what does not fit. [permit] is
    /// permission() as it was when these samples arrived.
    static void push(uint64_t permit, const float *samples, uint32_t frames,
                     uint32_t channels) noexcept
    {
        if (!isEnabled(permit) || sState.load() != permit ||
            samples == nullptr || channels == 0)
            return;
        if (sPushState != permit)
        {
            sPushState = permit;
            // The device had part of a block, and a period, in hand from
            // before the permission.
            sSkip = sInputSkip.load();
            if (sSkip == 0)
                sSkip = 1;
        }
        if (sSkip > 0)
        {
            sSkip -= frames < sSkip ? frames : sSkip;
            return;
        }

        const uint32_t write = sWrite.load(std::memory_order_relaxed);
        const uint32_t room =
            kCapacity - (write - sRead.load(std::memory_order_acquire));
        const uint32_t count = frames < room ? frames : room;
        for (uint32_t i = 0; i < count; ++i)
        {
            const float *frame = samples + static_cast<size_t>(i) * channels;
            const float left = playable(frame[0]);
            Slot &slot = slotAt(write + i);
            slot.left.store(left, std::memory_order_relaxed);
            slot.right.store(channels > 1 ? playable(frame[1]) : left,
                             std::memory_order_relaxed);
            slot.state.store(permit, std::memory_order_relaxed);
        }
        sWrite.store(write + count, std::memory_order_release);
    }

    /// Output callback only. Adds the monitored input to [frames] interleaved
    /// frames. Never waits. Plays only audio pushed under the permission in
    /// force now, and stops within kCheckFrames of losing it.
    static void mixInto(float *output, uint32_t frames, uint32_t channels,
                        uint32_t sampleRate) noexcept
    {
        const uint64_t word = sState.load();
        const uint32_t write = sWrite.load(std::memory_order_acquire);
        uint32_t read = sRead.load(std::memory_order_relaxed);
        if (!isEnabled(word) || output == nullptr || frames == 0 ||
            channels == 0 || sampleRate == 0)
        {
            silence();
            sRead.store(write, std::memory_order_release);
            return;
        }
        if (sPlayState != word)
        {
            sPlayState = word;
            silence();
            sMargin = kMinMargin;
        }
        while (read != write &&
               slotAt(read).state.load(std::memory_order_relaxed) != word)
            ++read;

        // The two devices run on their own clocks, and each moves a block at a
        // time. Start with enough for this block, one input block that comes
        // after it instead of before it, and a margin.
        const double ratio =
            static_cast<double>(sInputRate.load(std::memory_order_relaxed)) /
            sampleRate;
        const uint32_t late = sInputLate.load(std::memory_order_relaxed);
        const uint32_t target = neededFor(frames, ratio) + late + sMargin;
        uint32_t available = write - read;
        if (available > kCapacity - late)
        {
            // The ring filled up while no output was running. What it holds is
            // old, and newer input was dropped: start again with fresh input.
            stopVoice();
            read = write;
            available = 0;
        }
        // Far behind after a stall: go on from newer input.
        if (available > target + 3 * late + kMinMargin)
            stopVoice();
        if (!sPlaying && available >= target)
        {
            read = write - target;
            available = target;
            sPhase = 0.0;
            sGain = 0.0f;
            sPlaying = true;
            sMostLately = sMostBefore = 0;
            sFramesLately = 0;
        }

        // Then follow the drift between the clocks by playing slightly slower
        // or faster. The most there was lately is what counts: how much there
        // is right now also depends on which device came first this time, and
        // the next input block may be the late one.
        if (available > sMostLately)
            sMostLately = available;
        const uint32_t most =
            sMostLately > sMostBefore ? sMostLately : sMostBefore;
        double step = ratio;
        if (most < target)
            step -= ratio * kDriftCorrection;
        else if (most > target + kMinMargin)
            step += ratio * kDriftCorrection;
        sFramesLately += frames;
        if (sFramesLately >= kDriftWindowFrames)
        {
            sMostBefore = sMostLately;
            sMostLately = 0;
            sFramesLately = 0;
        }

        const float volume = sVolume.load();
        const auto mix = sMultitrack.load(std::memory_order_relaxed) ? addSoftLimited : add;
        for (uint32_t i = 0; i < frames; ++i)
        {
#if defined(SOLOUD_LIFECYCLE_TEST_HOOKS)
            if (i == kCheckFrames)
                SOLOUD_TEST_BARRIER(captureMonitorMix);
#endif
            if (i % kCheckFrames == 0 && sState.load() != word)
            {
                silence();
                break;
            }
            // Out of input: fade out, and wait until there is enough to start
            // again, with more in hand where callbacks come this unevenly.
            if (sPlaying && write - read < 2)
            {
                stopVoice();
                if (sMargin < kMaxMargin)
                    sMargin *= 2;
            }
            if (!sPlaying && sTailLeft == 0)
                break;

            float left = 0.0f;
            float right = 0.0f;
            if (sPlaying)
            {
                const Slot &from = slotAt(read);
                const Slot &to = slotAt(read + 1);
                if (from.state.load(std::memory_order_relaxed) != word ||
                    to.state.load(std::memory_order_relaxed) != word)
                {
                    silence();
                    break;
                }
                const float phase = static_cast<float>(sPhase);
                left = from.left.load(std::memory_order_relaxed);
                right = from.right.load(std::memory_order_relaxed);
                left += (to.left.load(std::memory_order_relaxed) - left) * phase;
                right +=
                    (to.right.load(std::memory_order_relaxed) - right) * phase;

                // Short ramp, so that starting and volume changes do not
                // click.
                if (sGain < volume)
                    sGain =
                        sGain + kGainStep < volume ? sGain + kGainStep : volume;
                else if (sGain > volume)
                    sGain =
                        sGain - kGainStep > volume ? sGain - kGainStep : volume;
                left *= sGain;
                right *= sGain;
                sLastLeft = left;
                sLastRight = right;

                sPhase += step;
                const uint32_t whole = static_cast<uint32_t>(sPhase);
                sPhase -= whole;
                read += whole < write - read ? whole : write - read;
            }
            if (sTailLeft > 0)
            {
                --sTailLeft;
                left += sTailFromLeft * sTailLeft / kTailFrames;
                right += sTailFromRight * sTailLeft / kTailFrames;
            }

            float *frame = output + static_cast<size_t>(i) * channels;
            if (channels == 1)
            {
                mix(frame[0], (left + right) * 0.5f);
            }
            else
            {
                mix(frame[0], left);
                mix(frame[1], right);
            }
        }
        sRead.store(read, std::memory_order_release);
    }

    /// Frames of input waiting to be played.
    static uint32_t buffered() noexcept
    {
        return sWrite.load() - sRead.load();
    }

private:
    // The whole permission in one word, so that it changes in one step:
    // generation - 1 (34 bits) | OutputReplacements under way (8) | holds (3) |
    // epoch (18) | enabled (1). The epoch tells apart the stretches of audio
    // within one generation. Every frame in the ring carries the word it was
    // pushed under and is played only under that same word.
    static constexpr uint64_t kEnabled = 1;
    static constexpr unsigned kHoldShift = 19;
    static constexpr uint64_t kOneReplacement = uint64_t{1} << 22;
    static constexpr unsigned kGenerationShift = 30;
    static constexpr uint64_t kEpochMask =
        (uint64_t{1} << kHoldShift) - 1 - kEnabled;
    static constexpr uint64_t kHeldMask =
        (uint64_t{1} << kGenerationShift) - (uint64_t{1} << kHoldShift);
    static constexpr uint32_t kCheckFrames = 32;
    static constexpr uint32_t kMinMargin = 64;
    static constexpr uint32_t kMaxMargin = 8192;
    static constexpr uint32_t kTailFrames = 64;
    // Far above full scale, far below where sums and products overflow.
    static constexpr float kMaxSample = 16.0f;
    // About 3 cents: inaudible, and more than two clocks are ever apart.
    static constexpr double kDriftCorrection = 1.0 / 512.0;
    static constexpr uint32_t kDriftWindowFrames = 8192;
    static constexpr float kGainStep = 1.0f / 64.0f;

    // The audio callbacks and revoke() must never wait.
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<uintptr_t>::is_always_lock_free);
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static_assert(std::atomic<float>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

    struct Slot
    {
        std::atomic<uint64_t> state;
        std::atomic<float> left;
        std::atomic<float> right;
    };

    /// 0 when a back end moved to another output that is not adopted yet.
    static uint32_t adoptedDeviceId() noexcept
    {
        const uint32_t deviceId = sAdoptedDeviceId.load();
        return sOutputKnown.load() &&
                       sSeenFirst.load() == sAdoptedFirst.load() &&
                       sSeenSecond.load() == sAdoptedSecond.load()
                   ? deviceId
                   : 0;
    }
    static bool isEnabled(uint64_t word) noexcept
    {
        return (word & kEnabled) != 0;
    }
    static uint64_t generationOf(uint64_t word) noexcept
    {
        return (word >> kGenerationShift) + 1;
    }
    // Disabled, in the same generation.
    static uint64_t nextEpoch(uint64_t word) noexcept
    {
        return (word & ~(kEpochMask | kEnabled)) |
               ((word + (kEnabled << 1)) & kEpochMask);
    }
    // Starts a new generation, disabled, and changes what holds it back with
    // [change], all in one step. Returns the new generation.
    template <typename Change>
    static uint64_t advance(Change change) noexcept
    {
        uint64_t word = sState.load();
        uint64_t next;
        do
        {
            next = (((word >> kGenerationShift) + 1) << kGenerationShift) |
                   change(word & kHeldMask);
        } while (!sState.compare_exchange_weak(word, next));
        return generationOf(next);
    }
    static Slot &slotAt(uint32_t index) noexcept
    {
        return sSlots[index % kCapacity];
    }
    // By its bits: std::isfinite() is always true under /fp:fast and
    // -ffast-math.
    static bool isFinite(float value) noexcept
    {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7fffffffu) < 0x7f800000u;
    }
    static float playable(float value) noexcept
    {
        if (!isFinite(value))
            return 0.0f;
        return value > kMaxSample ? kMaxSample
                                  : (value < -kMaxSample ? -kMaxSample : value);
    }
    // The device does not clip, and the sum can pass full scale.
    static inline std::atomic<bool> sMultitrack{false};
    static void addSoftLimited(float &sample, float value) noexcept
    {
        const float sum = playable(sample) + playable(value);
        constexpr float kKnee = 0.85f;
        constexpr float kRange = 0.999f - kKnee;
        sample = std::fabs(sum) <= kKnee ? sum :
            std::copysign(kKnee + kRange * std::tanh((std::fabs(sum) - kKnee) / kRange), sum);
    }

    static void add(float &sample, float monitored) noexcept
    {
        const float sum = (isFinite(sample) ? sample : 0.0f) + monitored;
        sample = sum > 1.0f ? 1.0f : (sum < -1.0f ? -1.0f : sum);
    }

    // Input frames that an output block takes.
    static uint32_t neededFor(uint32_t frames, double ratio) noexcept
    {
        const uint32_t period = sOutputPeriod.load(std::memory_order_relaxed);
        const double needed = (frames > period ? frames : period) * ratio + 2.0;
        return needed < kCapacity ? static_cast<uint32_t>(needed) : kCapacity;
    }
    // Whether the ring holds all that mixInto() may ever let pile up.
    static bool fits() noexcept
    {
        const uint32_t inputRate = sInputRate.load();
        const uint32_t outputRate = sOutputRate.load();
        if (inputRate == 0 || outputRate == 0)
            return false;
        const uint64_t needed =
            neededFor(0, static_cast<double>(inputRate) / outputRate);
        return needed + uint64_t{4} * sInputLate.load() + kMaxMargin +
                   kMinMargin <=
               kCapacity;
    }

    // Output callback only. Ends the voice with a short fade from where it is.
    static void stopVoice() noexcept
    {
        if (!sPlaying)
            return;
        sPlaying = false;
        // A fade still under way goes on inside the new one.
        sTailFromLeft = sLastLeft + sTailFromLeft * sTailLeft / kTailFrames;
        sTailFromRight = sLastRight + sTailFromRight * sTailLeft / kTailFrames;
        sTailLeft = kTailFrames;
        sLastLeft = sLastRight = 0.0f;
    }
    // Output callback only. For a permission that is gone: no fade.
    static void silence() noexcept
    {
        sPlaying = false;
        sTailLeft = 0;
        sTailFromLeft = sTailFromRight = 0.0f;
        sLastLeft = sLastRight = 0.0f;
    }

    static inline std::atomic<uint64_t> sState{0};
    static inline std::atomic<float> sVolume{0.0f};
    static inline std::mutex sSetterMutex;
    // The output that can be allowed, and the one the callback last ran on.
    static inline std::atomic<uintptr_t> sAdoptedFirst{0};
    static inline std::atomic<uintptr_t> sAdoptedSecond{0};
    static inline std::atomic<uintptr_t> sSeenFirst{0};
    static inline std::atomic<uintptr_t> sSeenSecond{0};
    static inline std::atomic<bool> sOutputKnown{false};
    static inline std::atomic<uint32_t> sAdoptedDeviceId{0};
    static inline std::atomic<uint32_t> sOutputRate{0};
    static inline std::atomic<uint32_t> sOutputPeriod{0};
    static inline std::atomic<uint32_t> sInputRate{0};
    // How much input one late callback can keep back.
    static inline std::atomic<uint32_t> sInputLate{0};
    static inline std::atomic<uint32_t> sInputSkip{0};

    // The ring: free-running indices, each moved by one side only.
    static inline Slot sSlots[kCapacity];
    static inline std::atomic<uint32_t> sWrite{0};
    static inline std::atomic<uint32_t> sRead{0};

    // The input callback's own.
    static inline uint64_t sPushState = 0;
    static inline uint32_t sSkip = 0;
    // The output callback's own.
    static inline uint64_t sPlayState = 0;
    static inline bool sPlaying = false;
    static inline double sPhase = 0.0;
    static inline float sGain = 0.0f;
    static inline uint32_t sMargin = kMinMargin;
    // What the voice added last, and the fade that follows a voice's end.
    static inline float sLastLeft = 0.0f;
    static inline float sLastRight = 0.0f;
    static inline uint32_t sTailLeft = 0;
    static inline float sTailFromLeft = 0.0f;
    static inline float sTailFromRight = 0.0f;
    // The most input in hand in this window and in the one before.
    static inline uint32_t sMostLately = 0;
    static inline uint32_t sMostBefore = 0;
    static inline uint32_t sFramesLately = 0;
};

#endif // CAPTURE_MONITOR_H
