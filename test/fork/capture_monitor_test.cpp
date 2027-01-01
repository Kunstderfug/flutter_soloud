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
#include <future>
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
        uint32_t deviceId = 99;
    };

    Monitor monitor()
    {
        Monitor result;
        CHECK(getCaptureMonitorState(&result.generation, &result.enabled,
                                     &result.volume,
                                     &result.deviceId) == noError);
        return result;
    }

    // Without the export's check that the device is still there: the devices
    // of these tests are made up.
    Monitor reportedOutput()
    {
        const CaptureMonitor::State state = CaptureMonitor::state();
        return {state.generation, state.enabled ? 1u : 0u, state.volume,
                state.outputDeviceId};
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
        CHECK(monitor().generation >= now.generation);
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

        // The tap is ahead by what is left of the engine's last block.
        const size_t frames = gRecorded.load();
        CHECK(tap.size() >= frames * 2);
        CHECK(tap.size() <= (frames + 1024) * 2);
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

    // What a back end reports once it has moved the running device.
    void reroute()
    {
        ma_device_notification notification = {};
        notification.pDevice = &SoLoud::gDevice;
        notification.type = ma_device_notification_type_rerouted;
        SoLoud::on_notification(&notification);
    }

    // The player starts the device again on a thread of its own, and that
    // revokes too.
    void endInterruption()
    {
        debugTriggerAudioInterruption(0);
        CHECK(startAudioDevice() == noError);
        uint64_t last = 0;
        waitFor([&last] {
            const uint64_t before = last;
            last = monitor().generation;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            return last == before;
        });
    }

    // No route notification in most of these: the null backend has none.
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
        endInterruption();

        // An output that moved by itself, seen by the callback.
        before = allow(1.0f);
        CaptureMonitor::adoptOutput({0, 2, true, 48000, 1024});
        waitFor([] { return monitor().enabled == 0; });
        checkRevoked(before);
        // Nor is the new one allowed before anybody has looked at it.
        uint64_t fresh = monitor().generation;
        CHECK(setCaptureMonitor(1, 1.0f, fresh) == invalidParameter);
        reroute();
        checkRevoked(fresh);
        allow(1.0f);

        // An output that could move without a word.
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        CaptureMonitor::adoptOutput({0, 0, false, 48000, 1024});
        CaptureMonitor::release(CaptureMonitor::kRerouting);
        fresh = monitor().generation;
        CHECK(setCaptureMonitor(1, 1.0f, fresh) == notImplemented);
        // One whose blocks the ring cannot hold.
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        CaptureMonitor::adoptOutput({0, 0, true, 48000, 65536});
        CaptureMonitor::release(CaptureMonitor::kRerouting);
        fresh = monitor().generation;
        CHECK(setCaptureMonitor(1, 1.0f, fresh) == audioFormatNotSupported);
        CHECK(monitor().enabled == 0);
        reroute();
        stopTake();
    }

    // The generation from before a change and one read during it: neither can
    // be allowed while the change lasts, nor after [end].
    void checkHeld(uint64_t before, const std::function<void()> &end)
    {
        checkRevoked(before);
        const uint64_t during = monitor().generation;
        CHECK(setCaptureMonitor(1, 1.0f, during) == invalidParameter);
        CHECK(monitor().enabled == 0);
        end();
        checkRevoked(before);
        checkRevoked(during);
    }

    void testHolds()
    {
        startTake();
        CHECK(startAudioDevice() == noError);
        uint64_t before = allow(1.0f);
        debugTriggerAudioInterruption(1);
        checkHeld(before, endInterruption);

        // The whole of an automatic change of output.
        before = allow(1.0f);
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        checkHeld(before, reroute);
        before = allow(1.0f);
        reroute();
        checkRevoked(before);

        // Two at once: the first to end does not let anything through.
        before = allow(1.0f);
        CaptureMonitor::hold(CaptureMonitor::kInterrupted);
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        checkHeld(before,
                  [] { CaptureMonitor::release(CaptureMonitor::kInterrupted); });
        checkHeld(monitor().generation - 1, reroute);
        allow(1.0f);
        stopTake();
    }

    // A block of input that waited while permission was taken and given again
    // belongs to the time before. The device is stopped, so this thread is the
    // output callback, and plays from the oldest input there is.
    void testLateInput()
    {
        using soloud_test::DeviceBarrier;
        CHECK(stopAudioDevice(1) == noError);
        gInput.store(0.75f);
        startTake();
        // More input than comes at once after the wait is needed to start.
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        CaptureMonitor::adoptOutput({0, 0, true, 48000, 9600});
        CaptureMonitor::release(CaptureMonitor::kRerouting);
        allow(1.0f);
        soloud_test::armBarrier(DeviceBarrier::captureInputArrived);
        soloud_test::waitBarrierReached(DeviceBarrier::captureInputArrived);
        revokeCaptureMonitor();
        allow(1.0f);
        gInput.store(0.015625f);
        soloud_test::releaseBarrier(DeviceBarrier::captureInputArrived);
        std::vector<float> output(960);
        waitFor([&output] {
            std::fill(output.begin(), output.end(), 0.0f);
            CaptureMonitor::mixInto(output.data(), 480, 2, 48000);
            for (const float sample : output)
                CHECK(sample >= 0.0f && sample <= 0.015625f);
            return output.back() == 0.015625f;
        });
        stopTake();
        reroute();
        CHECK(startAudioDevice() == noError);
    }

    // Turning it off and on at the same time leaves what one of them wanted,
    // not one's state with the other's volume.
    void testSettersInterleaved()
    {
        using soloud_test::DeviceBarrier;
        startTake();
        const uint64_t generation = allow(1.0f);
        soloud_test::armBarrier(DeviceBarrier::captureMonitorMuted);
        std::thread off([] { CHECK(setCaptureMonitor(0, 0.25f, 0) == noError); });
        soloud_test::waitBarrierReached(DeviceBarrier::captureMonitorMuted);
        std::future<PlayerErrors> on =
            std::async(std::launch::async, [generation] {
                return setCaptureMonitor(1, 1.5f, generation);
            });
        // It cannot get in between. revoke would not wait: see below.
        CHECK(on.wait_for(std::chrono::milliseconds(200)) ==
              std::future_status::timeout);
        soloud_test::releaseBarrier(DeviceBarrier::captureMonitorMuted);
        off.join();
        CHECK(on.get() == noError);
        CHECK(monitor().enabled == 1 && monitor().volume == 1.5f);

        soloud_test::armBarrier(DeviceBarrier::captureMonitorMuted);
        off = std::thread(
            [] { CHECK(setCaptureMonitor(0, 0.25f, 0) == noError); });
        soloud_test::waitBarrierReached(DeviceBarrier::captureMonitorMuted);
        CHECK(revokeCaptureMonitor() == generation + 1);
        soloud_test::releaseBarrier(DeviceBarrier::captureMonitorMuted);
        off.join();
        CHECK(monitor().enabled == 0 && monitor().volume == 0.25f);
        stopTake();
    }

    // A generation read during a hold, tried right when the hold ends.
    void testReleaseBoundary()
    {
        using soloud_test::DeviceBarrier;
        startTake();
        for (const bool replacement : {false, true})
        {
            allow(1.0f);
            std::promise<uint64_t> held;
            soloud_test::armBarrier(DeviceBarrier::captureMonitorReleased);
            std::thread holder([&held, replacement] {
                if (replacement)
                {
                    const CaptureMonitor::OutputReplacement replacing;
                    held.set_value(CaptureMonitor::state().generation);
                    return;
                }
                CaptureMonitor::hold(CaptureMonitor::kInterrupted);
                held.set_value(CaptureMonitor::state().generation);
                CaptureMonitor::release(CaptureMonitor::kInterrupted);
            });
            const uint64_t during = held.get_future().get();
            soloud_test::waitBarrierReached(
                DeviceBarrier::captureMonitorReleased);
            CHECK(setCaptureMonitor(1, 1.0f, during) == invalidParameter);
            CHECK(monitor().enabled == 0);
            const uint64_t fresh = allow(1.0f);
            CHECK(fresh == during + 1);
            soloud_test::releaseBarrier(DeviceBarrier::captureMonitorReleased);
            holder.join();
            // Nothing of the hold is left to come.
            CHECK(monitor().enabled == 1 && monitor().generation == fresh);
        }
        stopTake();
    }

    // The null device as if its hardware ran at [rate], set up the way
    // miniaudio does it when it moves a device to another output. Stopped.
    void setHardwareRate(uint32_t rate)
    {
        ma_device &device = SoLoud::gDevice;
        device.playback.internalPeriodSizeInFrames = 1024 * rate / 48000;
        device.playback.internalSampleRate = rate;
        CHECK(ma_device__post_init_setup(&device, ma_device_type_playback) ==
              MA_SUCCESS);
        CHECK(device.playback.converter.hasResampler == (rate != 48000));
        reroute();
    }

    // What the hardware is given, past everything miniaudio puts between it
    // and the data callback. The device is stopped, so this thread is the
    // output callback, and with no take the input callback too.
    void testHardwareSide(uint32_t rate)
    {
        CHECK(stopAudioDevice(1) == noError);
        setHardwareRate(rate);
        CaptureMonitor::setInput(48000, 480, 480);
        const std::vector<float> input(480 * 12, 0.25f);
        const uint32_t inputPerRequest = 100 * 48000 / rate + 1;
        std::vector<float> hardware(480 * 2);
        const auto request = [&](ma_uint32 frames) {
            std::fill(hardware.begin(), hardware.end(), 9.0f);
            ma_device__read_frames_from_client(&SoLoud::gDevice, frames,
                                               hardware.data());
            hardware.resize(static_cast<size_t>(frames) * 2);
            const std::vector<float> got = hardware;
            hardware.resize(480 * 2);
            return got;
        };
        const auto prime = [&] {
            CHECK(CaptureMonitor::enable(1.0f,
                                         CaptureMonitor::state().generation) ==
                  CaptureMonitor::Allowed::yes);
            // The first is skipped.
            for (const uint32_t frames : {960u, 480u * 12})
                CaptureMonitor::push(CaptureMonitor::permission(), input.data(),
                                     frames, 1);
            // Requests that do not line up with the engine's blocks.
            for (int i = 0; i < 5; ++i)
            {
                request(100);
                CaptureMonitor::push(CaptureMonitor::permission(), input.data(),
                                     inputPerRequest, 1);
            }
            CHECK(std::fabs(request(100).back() - 0.25f) < 0.001f);
        };
        const auto checkSilent = [&] {
            for (const ma_uint32 frames : {100u, 480u, 480u, 480u, 100u})
                for (const float sample : request(frames))
                    CHECK(sample == 0.0f);
        };
        prime();
        CaptureMonitor::revoke();
        checkSilent();

        prime();
        CaptureMonitor::mute();
        checkSilent();

        // CoreAudio restarts the device on its new output and reports it
        // later: the first request there must be silent already.
        prime();
        const uint64_t before = monitor().generation;
        CaptureMonitor::adoptOutput({7, 0, true, 48000, 1024});
        checkSilent();
        CHECK(monitor().enabled == 0 && monitor().generation > before);
        reroute();
        checkSilent();

        // miniaudio itself collects nothing.
        CHECK(SoLoud::gDevice.playback.intermediaryBufferCap == 0);
        setHardwareRate(48000);
        CHECK(startAudioDevice() == noError);
    }

    std::atomic<int> gConverterResets{0};

    // Reroutes that miniaudio makes by itself can rebuild the converter of a
    // stopped device, and restart it, without any lock of ours. So starting
    // must leave the converter alone, and the engine's block to the callback.
    void testStartTouchesNothingShared()
    {
        CHECK(stopAudioDevice(1) == noError);
        setHardwareRate(44100);
        ma_device &device = SoLoud::gDevice;
        ma_resampler &resampler = device.playback.converter.resampler;
        ma_resampling_backend_vtable *const real = resampler.pBackendVTable;
        ma_resampling_backend_vtable counting = *real;
        counting.onReset = [](void *, ma_resampling_backend *) -> ma_result {
            gConverterResets.fetch_add(1);
            return MA_SUCCESS;
        };
        resampler.pBackendVTable = &counting;
        std::vector<float> hardware(100 * 2);
        ma_device__read_frames_from_client(&device, 100, hardware.data());
        const ma_uint32 left = SoLoud::gEngineBlockLeft;
        CHECK(left > 0);

        // Nothing but the start itself: this output callback does nothing.
        const auto onData = device.onData;
        device.onData = [](ma_device *, void *, const void *, ma_uint32) {};
        CHECK(startAudioDevice() == noError);
        CHECK(stopAudioDevice(1) == noError);
        device.onData = onData;
        CHECK(gConverterResets.load() == 0);
        CHECK(SoLoud::gEngineBlockLeft == left);
        CHECK(SoLoud::gEngineBlockStale.load());
        // The next callback starts with a new block.
        SoLoud::soloud_miniaudio_audiomixer(&device, hardware.data(), nullptr,
                                            100);
        CHECK(!SoLoud::gEngineBlockStale.load());
        CHECK(SoLoud::gEngineBlockLeft == SoLoud::gEngineBlockFrames - 100);

        resampler.pBackendVTable = real;
        setHardwareRate(48000);
        CHECK(startAudioDevice() == noError);
    }

    ma_device_notification_proc gRealOnNotification = nullptr;

    // The output has moved, and nothing will say so again.
    void rerouteUnseen()
    {
        CaptureMonitor::adoptOutput({7, 0, true, 48000, 1024});
        CaptureMonitor::checkOutput(8, 0);
        reroute();
    }

    void testRerouteDuringOperation()
    {
        startTake();
        CHECK(startAudioDevice() == noError);
        uint64_t before = allow(1.0f);
        {
            const CaptureMonitor::OutputReplacement replacement;
            rerouteUnseen();
            CHECK(setCaptureMonitor(1, 1.0f, monitor().generation) ==
                  invalidParameter);
        }
        checkRevoked(before);
        before = allow(1.0f);

        // In the middle of a pause and of an explicit stop.
        ma_device &device = SoLoud::gDevice;
        for (const bool pause : {true, false})
        {
            gRealOnNotification = device.onNotification;
            device.onNotification = [](const ma_device_notification *what) {
                if (what->type == ma_device_notification_type_stopped)
                    rerouteUnseen();
                gRealOnNotification(what);
            };
            if (pause)
                CHECK(SoLoud::soloud_miniaudio_pause(nullptr) == 0);
            else
                CHECK(stopAudioDevice(1) == noError);
            device.onNotification = gRealOnNotification;
            checkRevoked(before);
            CHECK(startAudioDevice() == noError);
            before = allow(1.0f);
            // And the running output is the one it was given for.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            CHECK(monitor().enabled == 1 && monitor().generation == before);
        }
        stopTake();
    }

    // miniaudio moves the output by itself just as an operation has opened it.
    // It rewrites the device under a lock of its own, which the operation has
    // to take to read it (--tsan reports it otherwise).
    void testRerouteWhileOpening()
    {
        using soloud_test::DeviceBarrier;
        dispose();
        for (const bool opening : {true, false})
        {
            soloud_test::armBarrier(DeviceBarrier::monitorOutputOpened);
            std::thread operation([opening] {
                if (opening)
                    start();
                else
                    CHECK(changeDevice(-1) == noError);
            });
            soloud_test::waitBarrierReached(DeviceBarrier::monitorOutputOpened);
            ma_mutex *const mutex = SoLoud::outputRerouteMutex();
            CHECK(mutex != nullptr);
            ma_mutex_lock(mutex);
            setHardwareRate(44100);
            soloud_test::releaseBarrier(DeviceBarrier::monitorOutputOpened);
            // Time for the operation to get to the device.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            setHardwareRate(48000);
            ma_mutex_unlock(mutex);
            operation.join();

            CHECK(startAudioDevice() == noError);
            startTake();
            const uint64_t given = allow(1.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            CHECK(monitor().enabled == 1 && monitor().generation == given);
            stopTake();
        }
    }

    // Closing the output leaves no device to report. Nor does the null back
    // end, like every one but CoreAudio on macOS, ever report one.
    void testOutputDeviceClosed()
    {
        startTake();
        CHECK(startAudioDevice() == noError);
        CHECK(reportedOutput().deviceId == 0);
        const auto pretend = [] {
            const CaptureMonitor::OutputReplacement replacement;
            CaptureMonitor::adoptOutput({0, 0, true, 48000, 1024, 77});
        };
        pretend();
        CHECK(reportedOutput().deviceId == 77);
        // Paused: held back, so no device. A stopped output is still open.
        uint64_t unused = 0;
        unsigned int flag = 0;
        CHECK(pauseCapture(&unused, &unused, &unused, &unused, &unused, &unused,
                           &flag, &flag, &flag) == captureControlOk);
        CHECK(reportedOutput().deviceId == 0);
        CHECK(resumeCapture(&unused, &unused, &unused, &flag) ==
              captureControlOk);
        CHECK(reportedOutput().deviceId == 77);
        CHECK(stopAudioDevice(1) == noError);
        CHECK(reportedOutput().deviceId == 77);
        stopTake();
        CHECK(changeDevice(-1) == noError);
        CHECK(reportedOutput().deviceId == 0);
        pretend();
        CHECK(reportedOutput().deviceId == 77);
        dispose();
        CHECK(reportedOutput().deviceId == 0);
        start();
        CHECK(reportedOutput().deviceId == 0);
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

        // Pausing the take ends the permission, and resuming gives none.
        startTake();
        gInput.store(0.25f);
        before = allow(1.0f);
        uint64_t host = 0, frames = 0;
        unsigned int failed = 0, flushed = 0, stopped = 0;
        CHECK(pauseCapture(&host, &frames, &frames, &frames, &frames, &frames,
                           &failed, &flushed, &stopped) == captureControlOk);
        checkHeld(before, [] {
            uint64_t unused = 0;
            unsigned int started = 0;
            CHECK(resumeCapture(&unused, &unused, &unused, &started) ==
                  captureControlOk);
        });
        before = allow(1.0f);
        CHECK(pauseCapture(&host, &frames, &frames, &frames, &frames, &frames,
                           &failed, &flushed, &stopped) == captureControlOk);
        checkRevoked(before);
        before = monitor().generation;
        // A paused take that ends leaves the next one free to be monitored.
        CHECK(cancelCapture() == noError);
        checkRevoked(before);
        startTake();
        before = allow(1.0f);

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

    void setDevices(uint32_t inputRate, uint32_t inputBlock,
                    uint32_t outputRate, uint32_t outputBlock)
    {
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        CaptureMonitor::adoptOutput({0, 0, true, outputRate, outputBlock});
        CaptureMonitor::release(CaptureMonitor::kRerouting);
        CaptureMonitor::setInput(inputRate, inputBlock, inputBlock);
    }

    void enableRing(float volume)
    {
        CaptureMonitor::revoke();
        CHECK(CaptureMonitor::enable(volume,
                                     CaptureMonitor::state().generation) ==
              CaptureMonitor::Allowed::yes);
    }

    void push(const std::vector<float> &samples, uint32_t channels = 1)
    {
        CaptureMonitor::push(CaptureMonitor::permission(), samples.data(),
                             static_cast<uint32_t>(samples.size()) / channels,
                             channels);
    }

    // Two more than are played: the first may be from before the permission.
    void pushSome(const std::vector<float> &samples, uint32_t channels = 1)
    {
        for (int i = 0; i < 6; ++i)
            push(samples, channels);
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
        setDevices(48000, 480, 48000, 480);
        // Stereo stays stereo; further outputs get nothing; mono output gets
        // both sides; full scale is the limit; NaN is silence.
        std::vector<float> stereo(960);
        for (size_t i = 0; i < 480; ++i)
        {
            stereo[i * 2] = 0.5f;
            stereo[i * 2 + 1] = -0.25f;
        }
        enableRing(1.0f);
        pushSome(stereo, 2);
        std::vector<float> output = mixBlock(480, 4, 48000);
        CHECK(output[479 * 4] == 0.5f && output[479 * 4 + 1] == -0.25f);
        CHECK(output[479 * 4 + 2] == 0.0f && output[479 * 4 + 3] == 0.0f);

        enableRing(1.0f);
        pushSome(stereo, 2);
        CHECK(mixBlock(480, 1, 48000)[479] == 0.125f);

        enableRing(2.0f);
        pushSome(stereo, 2);
        CHECK(mixBlock(480, 2, 48000, 0.5f)[479 * 2] == 1.0f);

        std::vector<float> broken(
            480, std::numeric_limits<float>::quiet_NaN());
        enableRing(1.0f);
        pushSome(broken);
        for (const float sample : mixBlock(480, 2, 48000, 0.5f))
            CHECK(sample == 0.5f);

        // Buffered under one permission, silent under the next, in the same
        // generation too.
        enableRing(1.0f);
        pushSome(stereo, 2);
        CaptureMonitor::mute();
        CHECK(CaptureMonitor::enable(1.0f,
                                     CaptureMonitor::state().generation) ==
              CaptureMonitor::Allowed::yes);
        for (const float sample : mixBlock(480, 2, 48000))
            CHECK(sample == 0.0f);
        CHECK(CaptureMonitor::buffered() == 0);

        // Nothing reads: the ring fills, and stays bounded.
        enableRing(1.0f);
        for (int i = 0; i < 200; ++i)
        {
            push(stereo, 2);
            CHECK(CaptureMonitor::buffered() <= CaptureMonitor::kCapacity);
        }
        CHECK(CaptureMonitor::buffered() == CaptureMonitor::kCapacity);
        // All of that is old by now.
        for (const float sample : mixBlock(480, 2, 48000))
            CHECK(sample == 0.0f);
        CHECK(CaptureMonitor::buffered() == 0);
        CaptureMonitor::revoke();
    }

    bool finite(float value)
    {
        uint32_t bits;
        memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7f800000u) != 0x7f800000u;
    }

    // Also run with -ffast-math, which assumes that there are no such values.
    void testExtremes()
    {
        setDevices(48000, 480, 44100, 480);
        const float limit = std::numeric_limits<float>::max();
        const float infinite = std::numeric_limits<float>::infinity();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float pairs[][2] = {
            {nan, nan},       {infinite, -infinite}, {limit, -limit},
            {1e38f, -1e38f},  {nan, limit},          {-infinite, 0.5f},
            {nan, infinite}};
        for (const auto &pair : pairs)
        {
            std::vector<float> samples(480);
            for (size_t i = 0; i < 480; ++i)
                samples[i] = pair[i % 2];
            for (const uint32_t channels : {1u, 2u})
            {
                enableRing(2.0f);
                pushSome(samples);
                for (int i = 0; i < 2; ++i)
                {
                    for (const float sample :
                         mixBlock(480, channels, 44100, 0.5f))
                        CHECK(finite(sample) && sample >= -1.0f &&
                              sample <= 1.0f);
                }
            }
        }
        // Nor from the engine's side.
        const std::vector<float> input(480, 0.25f);
        for (const float engine : {nan, infinite, -infinite, limit, -limit})
        {
            enableRing(1.0f);
            pushSome(input);
            for (const float sample : mixBlock(480, 2, 44100, engine))
                CHECK(finite(sample) && sample >= -1.0f && sample <= 1.0f);
        }
        for (const float volume : {nan, infinite, -infinite, limit, -0.001f})
            CHECK(!CaptureMonitor::isValidVolume(volume));
        CaptureMonitor::revoke();
    }

    // The device had up to a period and part of a block in hand when the
    // permission came, so the first blocks after it hold input from before.
    void testMultiLimiter()
    {
        setDevices(48000, 480, 48000, 480);
        CaptureMonitor::setInput(48000, 480, 480, true);
        const auto last = [](float input, float engine) {
            enableRing(2.0f);
            pushSome(std::vector<float>(480, input));
            return mixBlock(480, 2, 48000, engine).back();
        };
        for (float sign : {-1.f, 1.f})
        {
            const float hot = last(sign, sign * 0.9f);
            CHECK(std::fabs(hot) <= 0.999f && std::fabs(hot) < 1.f);
            CHECK(hot * sign > 0.998f);
            CHECK(last(sign * 0.25f, 0.25f * sign) == 0.75f * sign);
        }
        CHECK(std::fabs(last(0.4255f, 0) - 0.851f) < 0.00001f);
        CHECK(last(0.45f, 0) < 0.9f && last(0.45f, 0) > 0.89f);
        for (const float bad : {NAN, INFINITY, -INFINITY})
        {
            CHECK(last(bad, 0.25f) == 0.25f);
            CHECK(last(0.25f, bad) == 0.5f);
        }
        enableRing(1);
        pushSome(std::vector<float>(480, 0.5f));
        const auto barrier = soloud_test::DeviceBarrier::captureMonitorMix;
        soloud_test::armBarrier(barrier);
        auto output = std::async(std::launch::async, [] { return mixBlock(480, 2, 48000); });
        soloud_test::waitBarrierReached(barrier);
        CaptureMonitor::revoke();
        soloud_test::releaseBarrier(barrier);
        const auto samples = output.get();
        CHECK(samples[62] > 0 && samples[64] == 0 && samples.back() == 0);
        CaptureMonitor::setInput(48000, 480, 480, false);
        CHECK(last(1, 0.9f) == 1);
        CaptureMonitor::revoke();
    }

    void testPartialInput()
    {
        setDevices(48000, 480, 48000, 480);
        CaptureMonitor::setInput(48000, 480, 960);
        const std::vector<float> old(480, 0.75f), input(480, 0.0625f);
        const auto check = [&] {
            float last = 0.0f;
            // Played as it comes, so that nothing old is passed over.
            for (int i = 0; i < 12; ++i)
            {
                push(i < 3 ? old : input);
                for (const float sample : mixBlock(480, 2, 48000))
                {
                    CHECK(sample >= 0.0f && sample <= 0.0625f);
                    last = sample;
                }
            }
            CHECK(last == 0.0625f);
        };
        enableRing(1.0f);
        check();
        // Off and on within the generation as well.
        CaptureMonitor::mute();
        CHECK(CaptureMonitor::enable(1.0f,
                                     CaptureMonitor::state().generation) ==
              CaptureMonitor::Allowed::yes);
        check();

        // Held up between arriving and being pushed.
        const uint64_t permit = CaptureMonitor::permission();
        enableRing(1.0f);
        for (int i = 0; i < 6; ++i)
            CaptureMonitor::push(permit, old.data(), 480, 1);
        CHECK(CaptureMonitor::buffered() == 0 ||
              mixBlock(480, 2, 48000)[479 * 2] == 0.0f);
        CaptureMonitor::revoke();
    }

    // Ten minutes with clocks that are off by [drift], and devices with their
    // own rates and block sizes: no gap, and no growing delay.
    void testDrift(uint32_t inputRate, uint32_t outputRate, uint32_t inputBlock,
                   uint32_t outputBlock, double drift)
    {
        setDevices(inputRate, inputBlock, outputRate, outputBlock);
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
                push(input);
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
            testDrift(192000, 48000, 256, 2048, drift);
            testDrift(48000, 48000, 4096, 4096, drift);
            testDrift(48000, 48000, 8192, 8192, drift);
        }
    }

    // Between a loss of input and its return there is silence, not a repeat,
    // and it is reached and left without a step.
    void testUnderrun()
    {
        setDevices(48000, 480, 48000, 480);
        enableRing(1.0f);
        const std::vector<float> input(480, 0.25f);
        std::vector<float> heard;
        const auto listen = [&](int blocks) {
            for (int i = 0; i < blocks; ++i)
            {
                const std::vector<float> output = mixBlock(480, 2, 48000);
                for (size_t j = 0; j < output.size(); j += 2)
                    heard.push_back(output[j]);
            }
            return heard.back();
        };
        pushSome(input);
        CHECK(listen(1) == 0.25f);
        CHECK(listen(6) == 0.0f);
        const size_t lost = heard.size();
        listen(1);
        for (size_t i = lost; i < heard.size(); ++i)
            CHECK(heard[i] == 0.0f);
        for (int i = 0; i < 4; ++i)
            push(input);
        CHECK(listen(1) == 0.25f);
        // A stall that leaves far too much: the same.
        for (int i = 0; i < 20; ++i)
            push(input);
        CHECK(listen(1) == 0.25f);
        float step = 0.0f;
        for (size_t i = 1; i < heard.size(); ++i)
            step = std::max(step, std::fabs(heard[i] - heard[i - 1]));
        // A 64th of what is played: both ramps are that long.
        CHECK(step <= 0.25f / 64.0f * 1.01f);

        // Taking the permission away is not faded.
        CaptureMonitor::revoke();
        heard.clear();
        listen(1);
        for (const float sample : heard)
            CHECK(sample == 0.0f);

        // Input that comes three blocks at a time runs out at first, and then
        // enough is kept in hand.
        enableRing(1.0f);
        size_t early = 0, later = 0;
        for (int i = 0; i < 3000; ++i)
        {
            if (i % 3 == 0)
                for (int j = 0; j < 3; ++j)
                    push(input);
            for (const float sample : mixBlock(480, 2, 48000))
                (i < 300 ? early : later) += sample != 0.25f;
        }
        CHECK(early > 0);
        CHECK(later == 0);
        CaptureMonitor::revoke();
    }

    // ------------------------------------------------------------------
    // The device reported with the generation, with no output open.

    constexpr uint32_t kNoSuchDevice = 0x7ffffff0;

    void adoptDevice(uint32_t deviceId)
    {
        CaptureMonitor::adoptOutput({deviceId, 0, true, 48000, 480, deviceId});
    }

    void testOutputDevice()
    {
        CHECK(reportedOutput().deviceId == 0);
        uint64_t before = reportedOutput().generation;
        {
            const CaptureMonitor::OutputReplacement replacement;
            adoptDevice(41);
            CHECK(reportedOutput().deviceId == 0);
        }
        Monitor now = reportedOutput();
        CHECK(now.deviceId == 41 && now.generation == before + 2);
        // The same output, only the permission is over.
        revokeCaptureMonitor();
        CHECK(reportedOutput().deviceId == 41);

        for (const CaptureMonitor::Hold reason :
             {CaptureMonitor::kCapturePaused, CaptureMonitor::kInterrupted,
              CaptureMonitor::kRerouting})
        {
            CaptureMonitor::hold(reason);
            CHECK(reportedOutput().deviceId == 0);
            CaptureMonitor::release(reason);
            CHECK(reportedOutput().deviceId == 41);
        }

        // It moved, and the new one is not adopted yet.
        CaptureMonitor::checkOutput(42, 0);
        CHECK(reportedOutput().deviceId == 0);
        CaptureMonitor::hold(CaptureMonitor::kRerouting);
        adoptDevice(42);
        CHECK(reportedOutput().deviceId == 0);
        CaptureMonitor::release(CaptureMonitor::kRerouting);
        CHECK(reportedOutput().deviceId == 42);

        // An output nothing is known of, then one that has no such id: its
        // handles are not one.
        for (const bool known : {false, true})
        {
            const CaptureMonitor::OutputReplacement replacement;
            CaptureMonitor::adoptOutput(
                {5, 6, known, 48000, 480, known ? 0u : 43u});
        }
        CHECK(reportedOutput().deviceId == 0);
        {
            const CaptureMonitor::OutputReplacement replacement;
            CaptureMonitor::adoptOutput({5, 6, false, 48000, 480, 43});
        }
        CHECK(reportedOutput().deviceId == 0);

        {
            const CaptureMonitor::OutputReplacement replacement;
            adoptDevice(kNoSuchDevice);
        }
        CHECK(reportedOutput().deviceId == kNoSuchDevice);
        // CoreAudio has no such device, as after it was removed.
#if defined(__APPLE__)
        CHECK(monitor().deviceId == 0);
#else
        CHECK(monitor().deviceId == kNoSuchDevice);
#endif
        {
            const CaptureMonitor::OutputReplacement replacement;
            CaptureMonitor::forgetOutputDevice();
        }
        CHECK(reportedOutput().deviceId == 0);
    }

    // The output is replaced just after a reader has read the old device.
    void testOutputDeviceNotTorn()
    {
        using soloud_test::DeviceBarrier;
        for (const bool stillReplacing : {false, true})
        {
            {
                const CaptureMonitor::OutputReplacement replacement;
                adoptDevice(51);
            }
            const uint64_t before = reportedOutput().generation;
            soloud_test::armBarrier(DeviceBarrier::captureMonitorStateRead);
            std::future<Monitor> reader = std::async(std::launch::async, reportedOutput);
            soloud_test::waitBarrierReached(
                DeviceBarrier::captureMonitorStateRead);
            CaptureMonitor::hold(CaptureMonitor::kRerouting);
            adoptDevice(52);
            if (!stillReplacing)
                CaptureMonitor::release(CaptureMonitor::kRerouting);
            soloud_test::releaseBarrier(DeviceBarrier::captureMonitorStateRead);
            const Monitor read = reader.get();
            CHECK(read.generation == before + (stillReplacing ? 1 : 2));
            CHECK(read.deviceId == (stillReplacing ? 0 : 52));
            if (stillReplacing)
                CaptureMonitor::release(CaptureMonitor::kRerouting);
        }
    }

    // Monitoring is turned on, at another volume, just after a reader has read
    // the old one. Both are of the same generation.
    void testStateNotTornByEnable()
    {
        using soloud_test::DeviceBarrier;
        setDevices(48000, 480, 48000, 480);
        enableRing(1.0f);
        CHECK(!CaptureMonitor::disable(-1.0f));
        const Monitor off = reportedOutput();
        CHECK(!off.enabled && off.volume == 1.0f);
        soloud_test::armBarrier(DeviceBarrier::captureMonitorStateRead);
        std::future<Monitor> reader = std::async(std::launch::async, reportedOutput);
        soloud_test::waitBarrierReached(DeviceBarrier::captureMonitorStateRead);
        CHECK(CaptureMonitor::enable(0.5f, off.generation) ==
              CaptureMonitor::Allowed::yes);
        soloud_test::releaseBarrier(DeviceBarrier::captureMonitorStateRead);
        const Monitor read = reader.get();
        CHECK(read.generation == off.generation);
        CHECK(read.enabled && read.volume == 0.5f);
        CaptureMonitor::revoke();
    }

    // Each round is three generations: the change, the new output, and the
    // same output after a revocation. So the generation alone tells which
    // device a reader must have been given.
    void testOutputDeviceStress()
    {
        constexpr uint32_t kRounds = 100000;
        {
            const CaptureMonitor::OutputReplacement replacement;
            CaptureMonitor::forgetOutputDevice();
        }
        const uint64_t base = reportedOutput().generation;
        // Every eighth round closes the output instead.
        const auto deviceOf = [](uint64_t round) {
            return round == 0 || round % 8 == 0 ? 0u
                                                : static_cast<uint32_t>(round);
        };
        std::atomic<bool> done{false};
        std::atomic<int> ready{0};
        std::atomic<uint64_t> found{0};
        std::vector<std::thread> readers;
        for (int i = 0; i < 3; ++i)
        {
            readers.emplace_back([&] {
                uint64_t last = 0;
                ready.fetch_add(1);
                while (!done.load())
                {
                    const Monitor read = reportedOutput();
                    CHECK(read.generation >= last && read.generation >= base);
                    last = read.generation;
                    const uint64_t since = read.generation - base;
                    CHECK(read.deviceId ==
                          (since % 3 == 1 ? 0 : deviceOf((since + 2) / 3)));
                    found.fetch_add(read.deviceId != 0);
                }
            });
        }
        waitFor([&ready] { return ready.load() == 3; });
        for (uint32_t round = 1; round <= kRounds; ++round)
        {
            const auto change = [&] {
                if (deviceOf(round) == 0)
                    CaptureMonitor::forgetOutputDevice();
                else
                    adoptDevice(round);
            };
            if (round % 2 == 0)
            {
                const CaptureMonitor::OutputReplacement replacement;
                change();
            }
            else
            {
                CaptureMonitor::hold(CaptureMonitor::kRerouting);
                change();
                CaptureMonitor::release(CaptureMonitor::kRerouting);
            }
            revokeCaptureMonitor();
        }
        done.store(true);
        for (std::thread &reader : readers)
            reader.join();
        CHECK(found.load() > 0);
        CHECK(reportedOutput().generation == base + 3ull * kRounds);
        const CaptureMonitor::OutputReplacement replacement;
        CaptureMonitor::forgetOutputDevice();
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
    CHECK(first.deviceId == 0);

    run("output device", testOutputDevice);
    run("output device not torn", testOutputDeviceNotTorn);
    run("state not torn by enable", testStateNotTornByEnable);
    run("output device stress", testOutputDeviceStress);
    run("ring", testRing);
    run("extremes", testExtremes);
    run("multi limiter", testMultiLimiter);
    run("partial input", testPartialInput);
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
        run("late input", testLateInput);
        run("hardware side", [] { testHardwareSide(48000); });
        run("hardware side at 44.1 kHz", [] { testHardwareSide(44100); });
        run("hardware side at 8 kHz", [] { testHardwareSide(8000); });
        run("start touches nothing shared", testStartTouchesNothingShared);
        run("output replaced", testOutputReplaced);
        run("holds", testHolds);
        run("release boundary", testReleaseBoundary);
        run("reroute during an operation", testRerouteDuringOperation);
        run("reroute while opening", testRerouteWhileOpening);
        run("setters interleaved", testSettersInterleaved);
        run("output device closed", testOutputDeviceClosed);
        run("replacement holds permission", testReplacementHoldsPermission);
        run("take and engine end", testTakeAndEngineEnd);
        run("arguments", testArguments);
        run("stress", testStress);
    }
    std::cout << "capture_monitor_test: PASS" << std::endl;
    return 0;
}
