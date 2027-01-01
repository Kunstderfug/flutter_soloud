// Deterministic V3 hardware and callbacks with a real session, monitor ring,
// writer and WavPack mirror. Built alongside capture_session_start_test.
#include "../../src/bindings.h"
#include "../../src/player.h"
#include "../../src/capture/capture_session.h"
#include "../../src/capture/capture_monitor.h"
#include "../../src/fork/fork_bindings.h"

#include "../support/out_of_memory_allocator.h"
#include <unistd.h>
#include <cassert>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>

namespace
{
ma_device_info inputs[2]{};
ma_device *opened = nullptr;
unsigned opens = 0;
bool usedDefaultInput = false;
ma_result initFailure = MA_SUCCESS;
ma_backend enumeratedBackend = ma_backend_wasapi;
unsigned pinnedOpens = 0;

ma_result initContext(const ma_backend *, ma_uint32, const ma_context_config *,
                      ma_context *context)
{
    context->backend = enumeratedBackend;
    return MA_SUCCESS;
}
unsigned width = 4;
unsigned hardware = 4;
ma_device_id selected{};

ma_result enumerate(ma_context *, ma_device_info **, ma_uint32 *,
                    ma_device_info **infos, ma_uint32 *count)
{
    *infos = inputs;
    *count = 2;
    return MA_SUCCESS;
}

ma_result describe(ma_device_info *info)
{
    info->nativeDataFormatCount = 1;
    info->nativeDataFormats[0].channels = hardware;
    return MA_SUCCESS;
}

ma_result openInput(ma_context *, const ma_device_config *config, ma_device *device)
{
    ++opens;
    usedDefaultInput = !config->capture.pDeviceID;
    assert(config->capture.channels == 0 || config->capture.channels == width);
    if (config->capture.pDeviceID)
        selected = *config->capture.pDeviceID;
    if (initFailure != MA_SUCCESS)
        return initFailure;
    device->capture.channels = device->capture.internalChannels = width;
    device->sampleRate = config->sampleRate;
    device->pUserData = config->pUserData;
    device->onData = config->dataCallback;
    opened = device;
    return MA_SUCCESS;
}

ma_result openPinned(const ma_backend *backends, ma_uint32 count,
                     const ma_context_config *, const ma_device_config *config,
                     ma_device *device)
{
    assert(backends && count == 1 && *backends == enumeratedBackend);
    assert(*backends != ma_backend_null);
    ++pinnedOpens;
    return openInput(nullptr, config, device);
}
}

namespace
{
bool immediate = false, failStart = false;
const float firstBlock[] = {.25f, -.5f, .125f, -.75f};
ma_result startInput(ma_device *device)
{
    if (immediate)
    {
        auto *session = static_cast<CaptureSession *>(device->pUserData);
        assert(!session->isHealthRunning());
        device->onData(device, nullptr, firstBlock, 1);
    }
    return failStart ? MA_ERROR : MA_SUCCESS;
}
}

#define ma_context_init initContext
#define ma_context_uninit(context) MA_SUCCESS
#define ma_device_init_ex openPinned
#define ma_context_get_devices enumerate
#define ma_context_get_device_info(ctx, type, id, info) describe(info)
#define ma_device_init openInput
#define ma_device_get_info(device, type, info) describe(info)
#define ma_device_start(device) startInput(device)
#define ma_device_stop(device) MA_SUCCESS
#define ma_device_is_started(device) false
#define ma_device_uninit(device) (opened = nullptr)
#define ma_data_converter_reset(converter) MA_SUCCESS
#include "../../src/capture/capture_session.cpp"
#undef ma_device_init_ex
#undef ma_context_uninit
#undef ma_context_init
#undef ma_context_get_devices
#undef ma_context_get_device_info
#undef ma_device_init
#undef ma_device_get_info
#undef ma_device_start
#undef ma_device_stop
#undef ma_device_is_started
#undef ma_device_uninit
#undef ma_data_converter_reset

// Explicit instantiations can name private members. Inspect publication
// counts and the actual ring without adding any hooks to the audio thread.
struct Sequence {};
struct Slots {};
template <class Tag, auto Member> struct Access
{
    friend auto readMember(Tag) { return Member; }
};
auto readMember(Sequence);
auto readMember(Slots);
template struct Access<Sequence, &CaptureSession::mLastInputBufferSeq>;
template struct Access<Slots, &CaptureMonitor::slotAt>;

static void formats()
{
    ma_device_info info{};
    for (unsigned n : {0, 1, 2, 4, 6, 8, 64, 128})
    {
        info.nativeDataFormatCount = 1;
        info.nativeDataFormats[0].channels = n;
        assert(captureNativeChannels(info) == std::min(2u, n));
        assert(captureNativeChannelsUnclamped(info) == std::min(64u, n));
    }
    info.nativeDataFormatCount = 2;
    assert(captureNativeChannelsUnclamped(info) == 0);
    ma_device d{};
    d.sampleRate = 48000;
    d.capture.channels = d.capture.internalChannels = 64;
    for (int off : {1, 61, 62, 63})
        assert(captureDeviceDeliversRouted(d, 48000, 2, 64, off) == (off == 62));
    for (int off : {-2, 0, 63, 64})
        assert(captureDeviceDeliversRouted(d, 48000, 1, 64, off) ==
               (off == 0 || off == 63));
    assert(!captureDeviceDeliversRouted(d, 44100, 2, 64, 0));
    assert(!captureDeviceDeliversRouted(d, 48000, 2, 1, 0));
    assert(!captureDeviceDeliversRouted(d, 48000, 2, 3, 2));
    d.capture.internalChannels = 1;
    assert(!captureDeviceDeliversRouted(d, 48000, 2, 64, 0));
    d.capture.internalChannels = 0;
    assert(captureDeviceDeliversRouted(d, 48000, 2, 0, 62));
    d.capture.channels = 1;
    assert(!captureDeviceDeliversRouted(d, 48000, 2, 0, 0));
}

static std::string devices()
{
    for (int i = 0; i < 2; ++i)
    {
        strcpy(inputs[i].name, "Twin");
        inputs[i].id.coreaudio[0] = 'A' + i;
    }
    char *names[2], *uids[2];
    unsigned ids[2], defaults[2], widths[2], count, available;
    assert(listCaptureDevicesV3(names, ids, defaults, widths, uids, 2,
                                &count, &available) == noError);
    assert(count == 2 && available == 2 && widths[0] == 4 && widths[1] == 4);
    assert(!strcmp(names[0], names[1]) && strcmp(uids[0], uids[1]));
    const std::string uid = uids[1];
    assert(uid == captureDeviceUid(inputs[1].id));
    freeListCaptureDevicesV3(names, uids, count);
    assert(!names[0] && !names[1] && !uids[0] && !uids[1]);
    assert(listCaptureDevicesV3(names, ids, defaults, widths, names, 2,
                                &count, &available) == invalidParameter);
    return uid;
}

static void exercise(CaptureSession &session, const std::string &path,
                     bool listen, int offset, unsigned channels, float db)
{
    CaptureFormat format;
    format.strict = true;
    format.listenOnly = listen;
    format.inputChannelOffset = offset;
    if (!listen)
    {
        format.mirrorFormat = captureMirrorWavPack;
        format.mirrorBitsPerSample = 24;
    }
    width = hardware = offset < 0 ? channels : 4;
    CaptureStartInfo start{};
    const auto mirror = path + ".wv";
    assert(session.start(listen ? "" : path, 48000, channels, 256, db, -1,
                         listen ? "" : mirror, format, &start) == noError);
    assert(start.channels == channels && start.mirrorActive == !listen);
    assert(!listen || (!studioFileExists(path) && !studioFileExists(mirror)));
    CaptureHealthInfo health{};
    assert(session.healthSnapshot(&health) == noError);
    assert(!health.writtenFrames && !health.overflowFrames && !health.silenceFrames &&
           !health.writerFailed && !health.mirrorFailed && health.mirrorActive == !listen);
    const unsigned frames = 8195;
    const float signal[] = {0.25f, -0.5f, 0.75f, -0.125f};
    std::vector<float> data(frames * width), expected;
    const float gain = std::pow(10.f, db / 20.f);
    double squares = 0;
    float peak = 0;
    for (unsigned i = 0; i < frames; ++i)
    {
        for (unsigned c = 0; c < width; ++c)
            data[i * width + c] = signal[c] * (i < 4096 ? 1.f : 0.5f);
        for (unsigned c = 0; c < channels; ++c)
        {
            const float v = data[i * width + std::max(0, offset) + c] * gain;
            expected.push_back(v);
            peak = std::max(peak, std::fabs(v));
            squares += static_cast<double>(v) * v;
        }
    }
    assert(CaptureMonitor::enable(1, CaptureMonitor::state().generation) ==
           CaptureMonitor::Allowed::yes);
    const auto permit = CaptureMonitor::permission();
    // Consume the monitor's pre-permission safety period.
    CaptureMonitor::push(permit, data.data(), 256, channels);
    const auto before = CaptureMonitor::buffered();
    auto &seq = session.*readMember(Sequence{});
    const auto previous = seq.load();
    opened->onData(opened, nullptr, data.data(), frames);
    assert(seq.load() == previous + 2);
    CaptureClockInfo clock{};
    assert(session.clockSnapshot(&clock) == noError);
    assert(clock.inputDeviceFrame == frames && clock.lastInputBufferEndFrame == frames &&
           clock.lastInputBufferHostTimeNanos > 0);
    CaptureLevelInfo level{};
    assert(session.levelSnapshot(&level) == noError);
    assert(level.currentPeak == peak && level.frameCount == frames);
    assert(level.currentRms == static_cast<float>(std::sqrt(squares / expected.size())));
    assert(CaptureMonitor::buffered() == before + frames);
    for (unsigned i = 0; i < frames; ++i)
    {
        auto &slot = readMember(Slots{})(before + i);
        assert(slot.state.load() == permit);
        assert(slot.left.load() == expected[i * channels]);
        assert(slot.right.load() == expected[i * channels + channels - 1]);
    }
    CapturePauseInfo pause{};
    CaptureResumeInfo resume{};
    if (listen)
    {
        assert(session.pause(&pause) == captureControlNotRecording);
        assert(session.resume(&resume) == captureControlNotRecording);
        assert(session.healthSnapshot(&health) == noError && !health.writtenFrames);
    }
    else
    {
        assert(session.pause(&pause) == captureControlOk && pause.flushed);
        assert(pause.fileFrameCount == frames && pause.mirrorFrameCount == frames);
        opened->onData(opened, nullptr, data.data(), 1);
        assert(session.resume(&resume) == captureControlOk && resume.resumeFrameIndex == frames);
        opened->onData(opened, nullptr, data.data(), 1);
        for (unsigned c = 0; c < channels; ++c)
            expected.push_back(expected[c]);
    }
    CaptureStopInfo stop{};
    assert(session.stop(&stop) == noError && !opened);
    assert(stop.sampleRate == 48000 && stop.channels == channels && !stop.writerFailed);
    assert(stop.frameCount == frames + !listen && !stop.writerOverflowFrames &&
           !stop.writerSilenceFrames && stop.firstInputBufferHostTimeNanos ==
               clock.lastInputBufferHostTimeNanos);
    assert(!CaptureMonitor::state().enabled && session.healthSnapshot(&health) == invalidParameter);
    if (listen)
    {
        assert(!stop.mirrorFormat && !stop.mirrorSucceeded && !stop.mirrorFrameCount);
        assert(!studioFileExists(path) && !studioFileExists(mirror));
        return;
    }
    assert(stop.mirrorSucceeded && stop.mirrorFrameCount == stop.frameCount);
    std::ifstream wav(path, std::ios::binary);
    wav.seekg(80);
    std::vector<float> actual(expected.size());
    assert(wav.read(reinterpret_cast<char *>(actual.data()), actual.size() * sizeof(float)));
    assert(actual == expected && wav.peek() == EOF);
    wav.close();
    assert(!remove(path.c_str()) && !remove(mirror.c_str()));
}

#include "capture_multi_test.inc"

static void startFailures(std::string path, const std::string &uid)
{
    assert(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
    unsigned rate, channels, mirror, active, handle;
    uint64_t session, capture, playback;
    const auto record = [&](unsigned frames) {
        return startCaptureV3(path.data(), 48000, 2, frames, 0, 0, 2, uid.c_str(),
                              24, nullptr, 0, 24, 128000, &rate, &channels,
                              &session, &capture, &mirror, &active);
    };
    const auto listen = [&](unsigned frames, const char *expected) {
        return startCaptureListenV3(48000, 2, frames, 0, 0, 2, expected,
                                    &rate, &channels, &session, &capture);
    };
    const auto noCleanup = [] {
        assert(!CaptureWriter::stopsForTesting);
        assert(!CaptureMirror::finishesForTesting);
        assert(!StudioFilePin::removalsForTesting);
    };
    const auto clearCounts = [] {
        CaptureWriter::stopsForTesting = 0;
        CaptureMirror::finishesForTesting = 0;
        StudioFilePin::removalsForTesting = 0;
    };
    const auto before = opens;
    for (unsigned frames : {kStudioMaxCaptureBufferFrames + 1, UINT32_MAX})
    {
        assert(record(frames) == invalidParameter);
        assert(listen(frames, uid.c_str()) == invalidParameter);
        assert(startCaptureAndPlayV3(
            path.data(), 0, 0, 48000, 2, frames, 1, 0, 0, false, 0, 0, 0,
            2, uid.c_str(), 24, nullptr, 0, 24, 128000, &handle, &rate,
            &channels, &session, &capture, &playback, &mirror, &active) ==
               invalidParameter);
        assert(opens == before && !studioFileExists(path));
    }
    // Even a coincidentally identical ID on a null backend cannot supply
    // a selected microphone. Neither a WAV nor a listener may start.
    enumeratedBackend = ma_backend_null;
    assert(record(256) == captureDeviceNotFound);
    assert(listen(256, uid.c_str()) == captureDeviceNotFound);
    assert(opens == before && !studioFileExists(path));
    enumeratedBackend = ma_backend_pulseaudio;
    for (const auto error : {MA_NO_DEVICE, MA_DOES_NOT_EXIST, MA_BUSY, MA_ACCESS_DENIED})
    {
        initFailure = error;
        const auto expected = error == MA_NO_DEVICE || error == MA_DOES_NOT_EXIST
                                  ? captureDeviceNotFound : unknownError;
        const auto attempts = opens;
        const auto pinnedBefore = pinnedOpens;
        clearCounts();
        assert(record(256) == expected);
        // Positive control for each cleanup probe.
        assert(CaptureWriter::stopsForTesting && CaptureMirror::finishesForTesting &&
               StudioFilePin::removalsForTesting);
        clearCounts();
        assert(listen(256, uid.c_str()) == expected);
        assert(captureDeviceUid(selected) == uid);
        assert(pinnedOpens == pinnedBefore + 2);
        assert(listen(256, nullptr) == unknownError);
        assert(pinnedOpens == pinnedBefore + 2);
        assert(opens == attempts + 3 && !opened && !studioFileExists(path));
        noCleanup();
    }
    initFailure = MA_SUCCESS;
    hardware = 3;
    assert(listen(256, uid.c_str()) == audioFormatNotSupported && !opened);
    noCleanup();
    hardware = 4;
    assert(listen(kStudioMaxCaptureBufferFrames, uid.c_str()) == noError);
    assert(cancelCapture() == noError && !opened);
    noCleanup();
    dispose();
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    formats();
    const std::string path = std::string(argv[1]) + "/route.wav";
    const auto uid = devices();
    Player player;
    player.mInited = true;
    CaptureSession session(player);
    CaptureFormat format;
    format.strict = true;
    format.inputChannelOffset = 2;
    CaptureStartInfo start{};
    for (const bool listen : {false, true})
    {
        format.listenOnly = listen;
        const auto reject = [&](unsigned rate, unsigned channels, unsigned frames,
                                float gain, int offset) {
            format.inputChannelOffset = offset;
            assert(session.start(listen ? "" : path, rate, channels, frames, gain,
                                 -1, "", format, &start) == invalidParameter);
            assert(!opens && !studioFileExists(path));
        };
        reject(0, 1, 256, 0, 0);
        reject(48000, 1, 0, 0, 0);
        reject(48000, 1, 256, NAN, 0);
        reject(48000, 2, 256, INFINITY, 0);
        reject(48000, 0, 256, 0, 0);
        reject(48000, 3, 256, 0, 0);
        reject(48000, 2, 256, 0, 1);
        reject(48000, 1, 256, 0, 64);
    }
    format.listenOnly = false;
    format.inputChannelOffset = 2;
    format.expectedDeviceUid = uid.c_str();
    inputs[1].id.coreaudio[0] = 'C';
    assert(session.start(path, 48000, 2, 256, 0, 1, "", format, &start) ==
           captureDeviceNotFound);
    assert(!opens && !studioFileExists(path));
    inputs[0].id.coreaudio[0] = 'B';
    hardware = 3;
    assert(session.start(path, 48000, 2, 256, 0, 1, "", format, &start) ==
           audioFormatNotSupported);
    assert(opens == 1 && captureDeviceUid(selected) == uid && !studioFileExists(path));
    hardware = 4;
    format.listenOnly = true;
    assert(session.start("", 48000, 2, 256, 0, 1, "", format, &start) == noError);
    assert(session.cancel() == noError && !opened);
    {
        CaptureMonitor::OutputReplacement replacing;
        CaptureMonitor::adoptOutput({1, 2, true, 48000, 256});
    }
    exercise(session, path, true, 2, 2, 0);
    exercise(session, path, false, 2, 2, 0);
    exercise(session, path, true, 1, 1, -6);
    exercise(session, path, false, 3, 1, -6);
    exercise(session, path, false, -1, 2, -6);
    exercise(session, path, false, -1, 2, 0);
    player.mInited = false;
    width = hardware = 4;
    startFailures(path, uid);
    multiTests(session, player, path, uid);
    std::cout << "capture_channel_routing_test: PASS\n";
}
