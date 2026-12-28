// Live monitoring: the microphone reaches the output device and nothing else,
// and stops at once when its permission ends. The whole plugin runs on
// miniaudio's null backend with a made-up input signal and a recording of what
// the device was given. Built and run by run_capture_monitor_test.sh.

// The backend itself, to reach its device.
#include "../../src/soloud/src/backend/miniaudio/soloud_miniaudio.cpp"

#include "../../src/bindings.h"
#include "../../src/fork/fork_bindings.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#define CHECK(condition)                                              \
    do                                                                \
    {                                                                 \
        if (!(condition))                                             \
        {                                                             \
            std::cerr << __FILE__ << ":" << __LINE__                  \
                      << ": failed: " #condition << std::endl;        \
            std::_Exit(1);                                            \
        }                                                             \
    } while (false)

namespace
{
    // What the microphone hears: a constant, so that every sample of it is
    // known wherever it turns up.
    std::atomic<float> gInput{0.25f};
    std::atomic<uint64_t> gInputBlocks{0};
    ma_device_data_proc gCaptureCallback = nullptr;

    void signalCallback(ma_device *device, void *output, const void *input,
                        ma_uint32 frames)
    {
        (void)input;
        static thread_local std::vector<float> signal;
        signal.assign(static_cast<size_t>(frames) * device->capture.channels,
                      gInput.load());
        gCaptureCallback(device, output, signal.data(), frames);
        gInputBlocks.fetch_add(1);
    }

    ma_result signalDeviceInit(ma_context *context,
                               const ma_device_config *config,
                               ma_device *device)
    {
        ma_device_config changed = *config;
        gCaptureCallback = config->dataCallback;
        changed.dataCallback = signalCallback;
        return ma_device_init(context, &changed, device);
    }
}

// The session itself, recording that signal. The script leaves both included
// sources out of the plugin's.
#define ma_device_init signalDeviceInit
#include "../../src/capture/capture_session.cpp"
#undef ma_device_init

namespace
{
    std::string gWavPath;
    unsigned int gRenderAhead = 0;

    void start()
    {
        prepareEngineInit(1);
        CHECK(initEngine(-1, 48000, 1024, 2, 0, 480, gRenderAhead) == noError);
    }

    void waitFor(const std::function<bool()> &condition)
    {
        for (int i = 0; i < 5000; ++i)
        {
            if (condition())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(!"timed out");
    }

    // ------------------------------------------------------------------
    // What the output device was given, after everything.

    constexpr size_t kRecordingFrames = 48000 * 8;
    std::vector<float> gRecording(kRecordingFrames * 2);
    std::atomic<size_t> gRecorded{0};
    std::atomic<uint64_t> gOutputBlocks{0};

    void recordingMixer(ma_device *device, void *output, const void *input,
                        ma_uint32 frames)
    {
        SoLoud::soloud_miniaudio_audiomixer(device, output, input, frames);
        const size_t start = gRecorded.load();
        if (start + frames <= kRecordingFrames)
        {
            memcpy(&gRecording[start * 2], output,
                   static_cast<size_t>(frames) * 2 * sizeof(float));
            gRecorded.store(start + frames);
        }
        gOutputBlocks.fetch_add(1);
    }

    // Leaves the device stopped, with nothing recorded.
    void recordOutput()
    {
        CHECK(stopAudioDevice(1) == noError);
        CHECK(ma_device_get_state(&SoLoud::gDevice) == ma_device_state_stopped);
        SoLoud::gDevice.onData = recordingMixer;
        gRecorded.store(0);
    }

    void waitForOutput(size_t frames)
    {
        const size_t target = gRecorded.load() + frames;
        CHECK(target <= kRecordingFrames);
        waitFor([target] { return gRecorded.load() >= target; });
    }

    // The null backend's callbacks come unevenly, so the monitor may run dry
    // for a block at any one moment.
    void waitUntilHeard(float sample)
    {
        waitFor([sample] {
            const size_t frames = gRecorded.load();
            return frames > 0 && gRecording[(frames - 1) * 2] == sample;
        });
    }

    // ------------------------------------------------------------------

    struct Monitor
    {
        uint64_t generation = 0;
        unsigned int enabled = 7;
        float volume = -1.0f;
    };

    Monitor monitor()
    {
        Monitor result;
        CHECK(getCaptureMonitorState(&result.generation, &result.enabled,
                                     &result.volume) == noError);
        return result;
    }

    // Allows monitoring on the output as it is now.
    uint64_t allow(float volume)
    {
        const uint64_t generation = monitor().generation;
        CHECK(setCaptureMonitor(1, volume, generation) == noError);
        const Monitor now = monitor();
        CHECK(now.enabled == 1);
        CHECK(now.volume == volume);
        CHECK(now.generation == generation);
        return generation;
    }

    // Monitoring is off, in a later generation, and stays off for a caller
    // that knows only the earlier one.
    void checkRevoked(uint64_t before)
    {
        const Monitor now = monitor();
        CHECK(now.enabled == 0);
        CHECK(now.generation > before);
        CHECK(setCaptureMonitor(1, 1.0f, before) == invalidParameter);
        CHECK(monitor().enabled == 0);
        CHECK(monitor().generation == now.generation);
    }

    void startTake(unsigned int channels = 1)
    {
        remove(gWavPath.c_str());
        unsigned int rate = 0, actual = 0, format = 0, active = 0;
        uint64_t session = 0, capture = 0;
        CHECK(startCaptureV2(const_cast<char *>(gWavPath.c_str()), 48000,
                             channels, 480, 0.0f, 0, 24, nullptr,
                             captureMirrorNone, 0, 0, &rate, &actual, &session,
                             &capture, &format, &active) == noError);
        CHECK(rate == 48000 && actual == channels);
        const uint64_t blocks = gInputBlocks.load();
        waitFor([blocks] { return gInputBlocks.load() > blocks; });
    }

    void stopTake()
    {
        unsigned int rate = 0, channels = 0, format = 0, mirrored = 0;
        unsigned int failed = 0;
        uint64_t frames = 0, unused = 0;
        CHECK(stopCapture(&rate, &channels, &frames, &unused, &unused, &unused,
                          &unused, &unused, &format, &mirrored, &unused,
                          &unused, &unused, &failed) == noError);
        CHECK(failed == 0 && frames > 0);
    }

    std::vector<float> wavSamples()
    {
        FILE *file = fopen(gWavPath.c_str(), "rb");
        CHECK(file != nullptr);
        std::string bytes;
        char buffer[4096];
        size_t count = 0;
        while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0)
            bytes.append(buffer, count);
        fclose(file);
        const size_t data = bytes.find("data");
        CHECK(data != std::string::npos);
        const auto *raw =
            reinterpret_cast<const unsigned char *>(bytes.data());
        std::vector<float> samples;
        for (size_t i = data + 8; i + 3 <= bytes.size(); i += 3)
        {
            const int32_t value = static_cast<int32_t>(
                static_cast<uint32_t>(raw[i]) << 8 |
                static_cast<uint32_t>(raw[i + 1]) << 16 |
                static_cast<uint32_t>(raw[i + 2]) << 24);
            samples.push_back(static_cast<float>(value / 2147483648.0));
        }
        return samples;
    }

    // Everything the mixer output stream has collected so far.
    std::vector<float> tapSamples()
    {
        CHECK(getMixerCaptureReadOffset() == 0);
        const size_t bytes = getMixerCaptureAvailableBytes();
        std::vector<float> samples(bytes / sizeof(float));
        memcpy(samples.data(), getMixerCaptureBufferPointer(),
               samples.size() * sizeof(float));
        return samples;
    }

    // ------------------------------------------------------------------

    // The device gets engine + microphone * volume; the mixer output stream
    // gets the engine alone, and the take the microphone alone. The device
    // and the stream are compared frame by frame.
    void testPostTap(bool engineSounds)
    {
        gInput.store(0.25f);
        unsigned int sound = 0, voice = 0;
        if (engineSounds)
        {
            CHECK(loadWaveform(2, false, 1.0f, 0.0f, &sound) == noError);
            setWaveformFreq(sound, 440.0f);
            CHECK(play(sound, 0, 0.2f, 0.0f, false, false, 0.0, 0.0, 0, 0,
                       1.0f, &voice) == noError);
        }
        recordOutput();
        // Room for all of it: nothing reads the stream.
        CHECK(startMixerCapture(0, -1, -1, 1 << 22, 1 << 21, 0) == noError);
        startTake();
        CHECK(startAudioDevice() == noError);
        waitForOutput(2400);
        allow(0.5f);
        waitForOutput(24000);
        // While it is on, the volume changes without a gap.
        allow(1.5f);
        waitForOutput(24000);
        CHECK(stopAudioDevice(1) == noError);
        const std::vector<float> tap = tapSamples();
        stopMixerCapture();
        stopTake();
        if (engineSounds)
            CHECK(stop(voice) == noError);

        const size_t frames = gRecorded.load();
        CHECK(tap.size() == frames * 2);
        float engine = 0.0f;
        size_t silent = 0, first = 0, second = 0;
        for (size_t i = 0; i < frames; ++i)
        {
            const float left = gRecording[i * 2] - tap[i * 2];
            const float right = gRecording[i * 2 + 1] - tap[i * 2 + 1];
            engine = std::max(engine, std::fabs(tap[i * 2]));
            // One microphone, in both ears.
            CHECK(std::fabs(left - right) < 1e-6f);
            CHECK(left > -1e-6f && left < 0.375f + 1e-6f);
            if (i < 2400)
                CHECK(left == 0.0f);
            silent += left == 0.0f;
            first += std::fabs(left - 0.125f) < 1e-6f;
            second += std::fabs(left - 0.375f) < 1e-6f;
        }
        CHECK(silent >= 2400);
        CHECK(first > 9600);
        CHECK(second > 9600);
        CHECK(engineSounds ? engine > 0.05f : engine == 0.0f);

        for (const float sample : wavSamples())
            CHECK(sample == 0.25f);
    }

    // revoke mutes the running device at once, and what was buffered is never
    // heard, not even once monitoring is allowed again.
    void testRevoke()
    {
        gInput.store(0.5f);
        recordOutput();
        startTake();
        CHECK(startAudioDevice() == noError);
        const uint64_t before = allow(1.0f);
        waitForOutput(12000);
        waitUntilHeard(0.5f);

        const uint64_t revoked = revokeCaptureMonitor();
        CHECK(revoked == before + 1);
        // The block being mixed may have begun before; the ones after not.
        const uint64_t block = gOutputBlocks.load();
        waitFor([block] { return gOutputBlocks.load() > block; });
        const size_t muted = gRecorded.load();
        checkRevoked(before);
        CHECK(monitor().generation == revoked);
        waitForOutput(4800);

        // A new, quieter input: anything louder would be old.
        gInput.store(0.0625f);
        const uint64_t input = gInputBlocks.load();
        waitFor([input] { return gInputBlocks.load() > input + 1; });
        const size_t again = gRecorded.load();
        allow(1.0f);
        waitForOutput(12000);
        CHECK(stopAudioDevice(1) == noError);
        size_t heard = 0;
        for (size_t i = muted; i < gRecorded.load(); ++i)
        {
            const float sample = gRecording[i * 2];
            if (i < again)
                CHECK(sample == 0.0f);
            CHECK(sample >= 0.0f && sample <= 0.0625f);
            heard += sample == 0.0625f;
        }
        CHECK(heard > 4800);
        stopTake();
    }

    // No route notification in any of these: the null backend has none.
    void testOutputReplaced()
    {
        gInput.store(0.25f);
        startTake();
        CHECK(startAudioDevice() == noError);

        uint64_t before = allow(1.0f);
        CHECK(changeDevice(-1) == noError);
        checkRevoked(before);
        CHECK(getAudioDeviceState() == audioDeviceStarted);

        before = allow(1.0f);
        CHECK(changeDevice(0) == noError);
        checkRevoked(before);

        // The replacement plays it only once it has been allowed.
        recordOutput();
        CHECK(startAudioDevice() == noError);
        waitForOutput(9600);
        for (size_t i = 0; i < gRecorded.load(); ++i)
            CHECK(gRecording[i * 2] == 0.0f);
        allow(1.0f);
        waitForOutput(9600);
        waitUntilHeard(0.25f);

        before = monitor().generation;
        CHECK(stopAudioDevice(1) == noError);
        checkRevoked(before);

        // A stopped device that went stale: starting it fails, and the player
        // opens a new one instead.
        before = allow(1.0f);
        soloud_test::failNextDeviceStarts(1);
        CHECK(startAudioDevice() == noError);
        CHECK(soloud_test::pendingForcedDeviceStartFailures() == 0);
        checkRevoked(before);
        CHECK(getAudioDeviceState() == audioDeviceStarted);

        before = allow(1.0f);
        debugTriggerAudioInterruption(1);
        checkRevoked(before);
        debugTriggerAudioInterruption(0);
        CHECK(startAudioDevice() == noError);

        // An output that moved by itself, seen by the callback.
        before = allow(1.0f);
        CaptureMonitor::adoptOutput({0, 2});
        waitFor([] { return monitor().enabled == 0; });
        checkRevoked(before);
        stopTake();
    }

    void testReplacementHoldsPermission()
    {
        startTake();
        uint64_t before = allow(1.0f);
        uint64_t during = 0;
        {
            const CaptureMonitor::OutputReplacement replacement;
            checkRevoked(before);
            during = monitor().generation;
            CHECK(setCaptureMonitor(1, 1.0f, during) == invalidParameter);
            CHECK(monitor().enabled == 0);
        }
        // Read while the output was being replaced: still over.
        checkRevoked(during);
        allow(1.0f);
        stopTake();
    }

    void testTakeAndEngineEnd()
    {
        // No take, nothing to monitor.
        const uint64_t idle = monitor().generation;
        CHECK(setCaptureMonitor(1, 1.0f, idle) == invalidParameter);
        CHECK(monitor().enabled == 0);

        startTake();
        uint64_t before = allow(1.0f);
        stopTake();
        checkRevoked(before);

        startTake();
        before = allow(1.0f);
        CHECK(cancelCapture() == noError);
        checkRevoked(before);

        // A paused take gives no input, but keeps the permission.
        startTake();
        gInput.store(0.25f);
        before = allow(1.0f);
        uint64_t host = 0, frames = 0;
        unsigned int failed = 0, flushed = 0, stopped = 0;
        CHECK(pauseCapture(&host, &frames, &frames, &frames, &frames, &frames,
                           &failed, &flushed, &stopped) == captureControlOk);
        CHECK(monitor().generation == before);
        CHECK(monitor().enabled == 1);

        dispose();
        CHECK(monitor().enabled == 0);
        CHECK(monitor().generation > before);
        CHECK(setCaptureMonitor(1, 1.0f, monitor().generation) ==
              backendNotInited);
        start();
    }

    void testArguments()
    {
        startTake();
        const uint64_t generation = allow(0.75f);
        const float bad[] = {std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity(),
                             -0.001f, 2.001f};
        for (const float volume : bad)
        {
            CHECK(setCaptureMonitor(1, volume, generation) == invalidParameter);
            Monitor now = monitor();
            CHECK(now.enabled == 1 && now.volume == 0.75f);
            CHECK(now.generation == generation);
            // Off is off, whatever the volume.
            CHECK(setCaptureMonitor(0, volume, generation) == invalidParameter);
            now = monitor();
            CHECK(now.enabled == 0 && now.volume == 0.75f);
            allow(0.75f);
        }
        CHECK(setCaptureMonitor(1, 0.5f, generation + 1) == invalidParameter);
        CHECK(setCaptureMonitor(1, 0.5f, 0) == invalidParameter);
        CHECK(monitor().enabled == 1 && monitor().volume == 0.75f);
        // Turning it off needs no current generation.
        CHECK(setCaptureMonitor(0, 0.5f, 0) == noError);
        CHECK(monitor().enabled == 0 && monitor().volume == 0.5f);
        CHECK(monitor().generation == generation);
        allow(0.0f);
        allow(2.0f);
        stopTake();
    }

    // ------------------------------------------------------------------
    // The ring alone, both callbacks on this thread.

    void enableRing(float volume)
    {
        CaptureMonitor::revoke();
        CHECK(CaptureMonitor::enable(volume,
                                     CaptureMonitor::state().generation));
    }

    std::vector<float> mixBlock(uint32_t frames, uint32_t channels,
                                uint32_t rate, float engine = 0.0f)
    {
        std::vector<float> output(static_cast<size_t>(frames) * channels,
                                  engine);
        CaptureMonitor::mixInto(output.data(), frames, channels, rate);
        return output;
    }

    void testRing()
    {
        // Stereo stays stereo; further outputs get nothing; mono output gets
        // both sides; full scale is the limit; NaN is silence.
        std::vector<float> stereo(960);
        for (size_t i = 0; i < 480; ++i)
        {
            stereo[i * 2] = 0.5f;
            stereo[i * 2 + 1] = -0.25f;
        }
        enableRing(1.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(stereo.data(), 480, 2, 48000);
        std::vector<float> output = mixBlock(480, 4, 48000);
        CHECK(output[479 * 4] == 0.5f && output[479 * 4 + 1] == -0.25f);
        CHECK(output[479 * 4 + 2] == 0.0f && output[479 * 4 + 3] == 0.0f);

        enableRing(1.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(stereo.data(), 480, 2, 48000);
        CHECK(mixBlock(480, 1, 48000)[479] == 0.125f);

        enableRing(2.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(stereo.data(), 480, 2, 48000);
        CHECK(mixBlock(480, 2, 48000, 0.5f)[479 * 2] == 1.0f);

        std::vector<float> broken(
            480, std::numeric_limits<float>::quiet_NaN());
        enableRing(1.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(broken.data(), 480, 1, 48000);
        for (const float sample : mixBlock(480, 2, 48000, 0.5f))
            CHECK(sample == 0.5f);

        // Buffered under one permission, silent under the next, in the same
        // generation too.
        enableRing(1.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(stereo.data(), 480, 2, 48000);
        CaptureMonitor::mute();
        CHECK(CaptureMonitor::enable(1.0f,
                                     CaptureMonitor::state().generation));
        for (const float sample : mixBlock(480, 2, 48000))
            CHECK(sample == 0.0f);
        CHECK(CaptureMonitor::buffered() == 0);

        // Nothing reads: the ring fills, and stays bounded.
        enableRing(1.0f);
        for (int i = 0; i < 200; ++i)
        {
            CaptureMonitor::push(stereo.data(), 480, 2, 48000);
            CHECK(CaptureMonitor::buffered() <= CaptureMonitor::kCapacity);
        }
        CHECK(CaptureMonitor::buffered() == CaptureMonitor::kCapacity);
        // All of that is old by now.
        for (const float sample : mixBlock(480, 2, 48000))
            CHECK(sample == 0.0f);
        CHECK(CaptureMonitor::buffered() == 0);
        CaptureMonitor::revoke();
    }

    // Ten minutes with clocks that are off by [drift], and devices with their
    // own rates and block sizes: no gap, and no growing delay.
    void testDrift(uint32_t inputRate, uint32_t outputRate, uint32_t inputBlock,
                   uint32_t outputBlock, double drift)
    {
        enableRing(1.0f);
        const std::vector<float> input(inputBlock, 0.25f);
        const double inputStep = inputBlock / (inputRate * (1.0 + drift));
        const double outputStep = static_cast<double>(outputBlock) / outputRate;
        double inputTime = 0.0, outputTime = 0.0;
        uint32_t most = 0;
        size_t gaps = 0;
        while (outputTime < 600.0)
        {
            if (inputTime <= outputTime)
            {
                CaptureMonitor::push(input.data(), inputBlock, 1, inputRate);
                inputTime += inputStep;
                continue;
            }
            const std::vector<float> output =
                mixBlock(outputBlock, 2, outputRate);
            if (outputTime > 1.0)
            {
                most = std::max(most, CaptureMonitor::buffered());
                for (const float sample : output)
                    gaps += sample != 0.25f;
            }
            outputTime += outputStep;
        }
        const double needed =
            static_cast<double>(outputBlock) * inputRate / outputRate;
        if (gaps != 0 || most > needed + 3.0 * inputBlock + 64)
            std::cerr << inputRate << "/" << inputBlock << " to " << outputRate
                      << "/" << outputBlock << " drift " << drift << ": "
                      << gaps << " gaps, " << most << " buffered" << std::endl;
        CHECK(gaps == 0);
        CHECK(most <= needed + 3.0 * inputBlock + 64);
        CaptureMonitor::revoke();
    }

    void testDrifts()
    {
        for (const double drift : {-0.0005, 0.0, 0.0005})
        {
            testDrift(48000, 48000, 480, 480, drift);
            testDrift(48000, 44100, 480, 512, drift);
            testDrift(44100, 48000, 1024, 256, drift);
            testDrift(48000, 48000, 128, 1024, drift);
        }
    }

    // Between a loss of input and its return there is silence, not a repeat.
    void testUnderrun()
    {
        enableRing(1.0f);
        const std::vector<float> input(480, 0.25f);
        for (int i = 0; i < 3; ++i)
            CaptureMonitor::push(input.data(), 480, 1, 48000);
        for (int i = 0; i < 6; ++i)
            mixBlock(480, 2, 48000);
        for (const float sample : mixBlock(480, 2, 48000))
            CHECK(sample == 0.0f);
        for (int i = 0; i < 4; ++i)
            CaptureMonitor::push(input.data(), 480, 1, 48000);
        CHECK(mixBlock(480, 2, 48000)[479 * 2] == 0.25f);
        CaptureMonitor::revoke();

        // Input that comes three blocks at a time runs out at first, and then
        // enough is kept in hand.
        enableRing(1.0f);
        size_t early = 0, later = 0;
        for (int i = 0; i < 3000; ++i)
        {
            if (i % 3 == 0)
                for (int j = 0; j < 3; ++j)
                    CaptureMonitor::push(input.data(), 480, 1, 48000);
            for (const float sample : mixBlock(480, 2, 48000))
                (i < 300 ? early : later) += sample != 0.25f;
        }
        CHECK(early > 0);
        CHECK(later == 0);
        CaptureMonitor::revoke();
    }

    // ------------------------------------------------------------------

    // Everything at once, with real devices: permission given and taken, the
    // output replaced and stopped, takes coming and going, engines closing.
    void testStress()
    {
        std::atomic<bool> done{false};
        std::atomic<uint64_t> allowed{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 2; ++i)
        {
            threads.emplace_back([&] {
                while (!done.load())
                {
                    const uint64_t generation = monitor().generation;
                    const PlayerErrors result =
                        setCaptureMonitor(1, 0.5f, generation);
                    CHECK(result == noError || result == invalidParameter ||
                          result == backendNotInited);
                    allowed.fetch_add(result == noError);
                    std::this_thread::yield();
                }
            });
        }
        threads.emplace_back([&] {
            uint64_t last = 0;
            while (!done.load())
            {
                const uint64_t generation = revokeCaptureMonitor();
                CHECK(generation > last);
                last = generation;
                std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
        });
        threads.emplace_back([&] {
            while (!done.load())
            {
                setCaptureMonitor(0, 0.25f, 0);
                std::this_thread::sleep_for(std::chrono::microseconds(700));
            }
        });
        threads.emplace_back([&] {
            while (!done.load())
            {
                changeDevice(-1);
                stopAudioDevice(1);
                startAudioDevice();
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
        });
        for (int round = 0; round < 6; ++round)
        {
            for (int take = 0; take < 3; ++take)
            {
                startTake(1 + take % 2);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                if (take == 0)
                    stopTake();
                else if (take == 1)
                    CHECK(cancelCapture() == noError);
                // The last one is still running when the engine closes.
            }
            dispose();
            start();
        }
        done.store(true);
        for (std::thread &thread : threads)
            thread.join();
        CHECK(allowed.load() > 0);
        dispose();
        CHECK(monitor().enabled == 0);
        CHECK(setCaptureMonitor(1, 1.0f, monitor().generation) ==
              backendNotInited);
        CHECK(setCaptureMonitor(0, 1.0f, 0) == noError);
    }

    void run(const char *name, const std::function<void()> &test)
    {
        std::cout << name << std::endl;
        test();
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    gWavPath = std::string(argv[1]) + "/take.wav";

    const Monitor first = monitor();
    CHECK(first.generation == 1 && first.enabled == 0);

    run("ring", testRing);
    run("drift", testDrifts);
    run("underrun", testUnderrun);
    // Nothing playing must not stop the device here.
    setAudioDeviceIdleTimeout(-1);
    for (const unsigned int renderAhead : {0u, 2048u})
    {
        gRenderAhead = renderAhead;
        start();
        std::cout << "render ahead " << renderAhead << std::endl;
        run("post tap", [] { testPostTap(false); });
        run("post tap with sound", [] { testPostTap(true); });
        run("revoke", testRevoke);
        run("output replaced", testOutputReplaced);
        run("replacement holds permission", testReplacementHoldsPermission);
        run("take and engine end", testTakeAndEngineEnd);
        run("arguments", testArguments);
        run("stress", testStress);
    }
    std::cout << "capture_monitor_test: PASS" << std::endl;
    return 0;
}
