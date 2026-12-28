#ifndef CAPTURE_MONITOR_H
#define CAPTURE_MONITOR_H

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
/// output, or ends the take, revokes, and the app has to allow the new
/// generation once it has looked at the new output.
///
/// All state is process-wide and never destroyed, so no callback, however
/// late, can reach freed memory. Header-only, for every list of sources to
/// stay as it is.
class CaptureMonitor
{
public:
    static constexpr float kMaxVolume = 2.0f;
    /// Frames the ring holds. A power of two.
    static constexpr uint32_t kCapacity = 16384;

    struct State
    {
        uint64_t generation;
        bool enabled;
        float volume;
    };

    static State state() noexcept
    {
        const uint64_t word = sState.load();
        return {generationOf(word), isEnabled(word), sVolume.load()};
    }

    /// Mutes, makes all buffered audio unplayable and starts a new generation,
    /// which it returns. Any thread, also one that must not wait: takes no
    /// lock, allocates nothing and touches no engine.
    static uint64_t revoke() noexcept
    {
        uint64_t word = sState.load();
        uint64_t next;
        do
        {
            next = ((word >> kGenerationShift) + 1) << kGenerationShift;
        } while (!sState.compare_exchange_weak(word, next));
        return generationOf(next);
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

    /// Makes all buffered audio unplayable and leaves the permission alone.
    static void dropBuffered() noexcept
    {
        uint64_t word = sState.load();
        while (isEnabled(word) &&
               !sState.compare_exchange_weak(word, nextEpoch(word) | kEnabled))
        {
        }
    }

    static bool isValidVolume(float volume) noexcept
    {
        return std::isfinite(volume) && volume >= 0.0f && volume <= kMaxVolume;
    }

    static void setVolume(float volume)
    {
        std::lock_guard<std::mutex> lock(sSetterMutex);
        sVolume.store(volume);
    }

    /// Turns monitoring on, or changes its volume while it is on. False, with
    /// nothing changed, if [expectedGeneration] is over or an output is being
    /// replaced. A revoke() during this call always wins.
    static bool enable(float volume, uint64_t expectedGeneration)
    {
        // Only for the volume and the state to change together. revoke() never
        // takes it.
        std::lock_guard<std::mutex> lock(sSetterMutex);
        const float previousVolume = sVolume.load();
        uint64_t word = sState.load();
        while (generationOf(word) == expectedGeneration &&
               sReplacements.load() == 0)
        {
            // Before the state, so that it never starts at the old volume.
            sVolume.store(volume);
            const uint64_t next =
                isEnabled(word) ? word : (nextEpoch(word) | kEnabled);
            if (sState.compare_exchange_strong(word, next))
                return true;
        }
        sVolume.store(previousVolume);
        return false;
    }

    /// Held while the output device is replaced, stopped or closed: revokes at
    /// once, and nothing can be allowed until it is over. The generation read
    /// meanwhile is over too by then.
    class OutputReplacement
    {
    public:
        OutputReplacement() noexcept
        {
            sReplacements.fetch_add(1);
            revoke();
        }
        ~OutputReplacement()
        {
            revoke();
            sReplacements.fetch_sub(1);
        }
        OutputReplacement(const OutputReplacement &) = delete;
        OutputReplacement &operator=(const OutputReplacement &) = delete;
    };

    /// What the operating system's output is known by: two of its handles.
    struct OutputIdentity
    {
        uintptr_t first;
        uintptr_t second;
    };

    /// [output] is the one the next generation will be allowed for.
    static void adoptOutput(OutputIdentity output) noexcept
    {
        sOutputFirst.store(output.first);
        sOutputSecond.store(output.second);
    }

    /// Revokes if the output is no longer the adopted one: some back ends move
    /// a running device to another output and only report it afterwards. Call
    /// from the output callback before mixInto().
    static void checkOutput(OutputIdentity output) noexcept
    {
        if (sOutputFirst.load(std::memory_order_relaxed) == output.first &&
            sOutputSecond.load(std::memory_order_relaxed) == output.second)
            return;
        revoke();
        adoptOutput(output);
    }

    /// Input callback only. Never waits. Drops what does not fit.
    static void push(const float *samples, uint32_t frames, uint32_t channels,
                     uint32_t sampleRate) noexcept
    {
        const uint64_t word = sState.load();
        if (!isEnabled(word) || samples == nullptr || channels == 0 ||
            sampleRate == 0)
            return;
        if (sPushState != word)
        {
            sPushState = word;
            sInputBlock.store(0, std::memory_order_relaxed);
        }
        if (frames > sInputBlock.load(std::memory_order_relaxed))
            sInputBlock.store(frames, std::memory_order_relaxed);
        sInputRate.store(sampleRate, std::memory_order_relaxed);

        const uint32_t write = sWrite.load(std::memory_order_relaxed);
        const uint32_t room =
            kCapacity - (write - sRead.load(std::memory_order_acquire));
        const uint32_t count = frames < room ? frames : room;
        for (uint32_t i = 0; i < count; ++i)
        {
            const float *frame = samples + static_cast<size_t>(i) * channels;
            const float left = finiteOrZero(frame[0]);
            Slot &slot = slotAt(write + i);
            slot.left.store(left, std::memory_order_relaxed);
            slot.right.store(channels > 1 ? finiteOrZero(frame[1]) : left,
                             std::memory_order_relaxed);
            slot.state.store(word, std::memory_order_relaxed);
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
            sPlaying = false;
            sRead.store(write, std::memory_order_release);
            return;
        }
        if (sPlayState != word)
        {
            sPlayState = word;
            sPlaying = false;
            sMargin = kMinMargin;
        }
        while (read != write &&
               slotAt(read).state.load(std::memory_order_relaxed) != word)
            ++read;

        // The two devices run on their own clocks, and each moves a block at a
        // time. Start with enough for this block, one input block that comes
        // after it instead of before it, and a margin.
        const uint32_t block = sInputBlock.load(std::memory_order_relaxed);
        const double ratio =
            static_cast<double>(sInputRate.load(std::memory_order_relaxed)) /
            sampleRate;
        const double wanted = frames * ratio + 2.0;
        const uint32_t needed = wanted < kCapacity / 4
                                    ? static_cast<uint32_t>(wanted)
                                    : kCapacity / 4;
        const uint32_t late = block < kCapacity / 4 ? block : kCapacity / 4;
        const uint32_t target = needed + late + sMargin;
        uint32_t available = write - read;
        if (available > kCapacity - late)
        {
            // The ring filled up while no output was running. What it holds is
            // old, and newer input was dropped: start again with fresh input.
            sPlaying = false;
            sRead.store(write, std::memory_order_release);
            return;
        }
        // Not enough to start, or far behind after a stall.
        if (!sPlaying || available > target + 3 * late + kMinMargin)
        {
            if (available < target)
            {
                sRead.store(read, std::memory_order_release);
                return;
            }
            read = write - target;
            available = target;
            if (!sPlaying)
            {
                sPhase = 0.0;
                sGain = 0.0f;
            }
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
        for (uint32_t i = 0; i < frames; ++i)
        {
            if (i % kCheckFrames == 0 && sState.load() != word)
            {
                sPlaying = false;
                break;
            }
            // Out of input: silence until there is enough to start again,
            // with more in hand where the callbacks come this unevenly.
            if (write - read < 2)
            {
                sPlaying = false;
                if (sMargin < kMaxMargin)
                    sMargin *= 2;
                break;
            }
            const Slot &from = slotAt(read);
            const Slot &to = slotAt(read + 1);
            if (from.state.load(std::memory_order_relaxed) != word ||
                to.state.load(std::memory_order_relaxed) != word)
            {
                sPlaying = false;
                break;
            }
            const float phase = static_cast<float>(sPhase);
            float left = from.left.load(std::memory_order_relaxed);
            float right = from.right.load(std::memory_order_relaxed);
            left += (to.left.load(std::memory_order_relaxed) - left) * phase;
            right += (to.right.load(std::memory_order_relaxed) - right) * phase;

            // Short ramp, so that starting and volume changes do not click.
            if (sGain < volume)
                sGain = sGain + kGainStep < volume ? sGain + kGainStep : volume;
            else if (sGain > volume)
                sGain = sGain - kGainStep > volume ? sGain - kGainStep : volume;

            float *frame = output + static_cast<size_t>(i) * channels;
            if (channels == 1)
            {
                add(frame[0], (left + right) * 0.5f * sGain);
            }
            else
            {
                add(frame[0], left * sGain);
                add(frame[1], right * sGain);
            }

            sPhase += step;
            const uint32_t whole = static_cast<uint32_t>(sPhase);
            sPhase -= whole;
            read += whole < write - read ? whole : write - read;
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
    // generation - 1 | epoch | enabled. The epoch tells apart the stretches of
    // audio within one generation. Every frame in the ring carries the word it
    // was pushed under and is played only under that same word.
    static constexpr uint64_t kEnabled = 1;
    static constexpr unsigned kGenerationShift = 21;
    static constexpr uint64_t kGenerationMask = ~uint64_t{0}
                                                << kGenerationShift;
    static constexpr uint32_t kCheckFrames = 32;
    static constexpr uint32_t kMinMargin = 64;
    static constexpr uint32_t kMaxMargin = 2048;
    // About 3 cents: inaudible, and more than two clocks are ever apart.
    static constexpr double kDriftCorrection = 1.0 / 512.0;
    static constexpr uint32_t kDriftWindowFrames = 8192;
    static constexpr float kGainStep = 1.0f / 64.0f;

    struct Slot
    {
        std::atomic<uint64_t> state;
        std::atomic<float> left;
        std::atomic<float> right;
    };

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
        return (word & kGenerationMask) |
               (((word & ~kEnabled) + 2) & ~kGenerationMask);
    }
    static Slot &slotAt(uint32_t index) noexcept
    {
        return sSlots[index % kCapacity];
    }
    static float finiteOrZero(float value) noexcept
    {
        return std::isfinite(value) ? value : 0.0f;
    }
    // The device does not clip, and the sum can pass full scale.
    static void add(float &sample, float monitored) noexcept
    {
        const float sum = sample + monitored;
        sample = sum > 1.0f ? 1.0f : (sum < -1.0f ? -1.0f : sum);
    }

    static inline std::atomic<uint64_t> sState{0};
    static inline std::atomic<float> sVolume{0.0f};
    static inline std::atomic<int> sReplacements{0};
    static inline std::mutex sSetterMutex;
    static inline std::atomic<uintptr_t> sOutputFirst{0};
    static inline std::atomic<uintptr_t> sOutputSecond{0};

    // The ring: free-running indices, each moved by one side only.
    static inline Slot sSlots[kCapacity];
    static inline std::atomic<uint32_t> sWrite{0};
    static inline std::atomic<uint32_t> sRead{0};
    static inline std::atomic<uint32_t> sInputRate{0};
    static inline std::atomic<uint32_t> sInputBlock{0};

    // The input callback's own.
    static inline uint64_t sPushState = 0;
    // The output callback's own.
    static inline uint64_t sPlayState = 0;
    static inline bool sPlaying = false;
    static inline double sPhase = 0.0;
    static inline float sGain = 0.0f;
    static inline uint32_t sMargin = kMinMargin;
    // The most input in hand in this window and in the one before.
    static inline uint32_t sMostLately = 0;
    static inline uint32_t sMostBefore = 0;
    static inline uint32_t sFramesLately = 0;
};

#endif // CAPTURE_MONITOR_H
