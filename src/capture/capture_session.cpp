#include "capture_session.h"

#include "capture_format.h"
#include "capture_monitor.h"
#include "capture_processing.h"
#include "../device_lifecycle_test_hooks.h"
#include "player.h"
#include "soloud.h"
#include "studio_file.h"
#include "wav_file.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

// fork: MSVC deprecates the POSIX strdup name (C4996, an error under /WX).
// _strdup also allocates with malloc(), so callers still free() the result.
#if defined(_MSC_VER)
#define fork_strdup _strdup
#else
#define fork_strdup strdup
#endif

namespace SoLoud
{
    extern ma_context context;
    ma_result miniaudio_listCaptureDevices(std::vector<ma_device_info> &aDevices,
                                           bool aWithNativeFormats);
    double miniaudio_getCaptureInputLatency(ma_device *pDevice);
}

namespace
{
    // Fast-math builds may fold std::isfinite to true. Test the exponent
    // directly as well, including after converting dB to float gain.
    bool finiteGain(float gain)
    {
        uint32_t bits;
        memcpy(&bits, &gain, sizeof(bits));
        return std::isfinite(gain) && (bits & 0x7f800000u) != 0x7f800000u;
    }

    // Runs [undo] when the scope ends, by return or by exception, unless
    // dismissed. [undo] must not throw.
    template <typename Undo>
    class Rollback
    {
    public:
        explicit Rollback(Undo undo) : mUndo(undo) {}
        ~Rollback()
        {
            if (mArmed)
                mUndo();
        }
        Rollback(const Rollback &) = delete;
        Rollback &operator=(const Rollback &) = delete;
        void dismiss() { mArmed = false; }

    private:
        Undo mUndo;
        bool mArmed = true;
    };
}

CaptureSession::CaptureSession(Player &player) : mPlayer(player)
{
}

CaptureSession::~CaptureSession()
{
    cancel();
}

std::vector<CaptureDevice> CaptureSession::listDevices(bool withNativeChannels, bool routed)
{
    std::vector<CaptureDevice> result;
    std::vector<ma_device_info> infos;
#if defined(MA_HAS_COREAUDIO) || defined(__ANDROID__)
    // Capture opens on the engine's context here (see start()), so list on
    // the same context settings. On iOS a default context would set the
    // session category and deactivate the session on uninit, which stops
    // the engine's output.
    if (SoLoud::miniaudio_listCaptureDevices(infos, withNativeChannels) != MA_SUCCESS)
        return result;
#else
    // Capture uses the default backend list, which can differ from the
    // playback engine's on Linux. Keep the chosen backend with its IDs.
    ma_context context;
    ma_device_info *playbackInfos;
    ma_uint32 playbackCount;
    ma_device_info *captureInfos;
    ma_uint32 captureCount;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS)
        return result;
    const auto closeContext = [&context] { ma_context_uninit(&context); };
    const Rollback<decltype(closeContext)> contextGuard(closeContext);
    if (ma_context_get_devices(&context, &playbackInfos, &playbackCount,
                               &captureInfos, &captureCount) != MA_SUCCESS)
        return result;
    infos.assign(captureInfos, captureInfos + captureCount);
    if (withNativeChannels)
    {
        // Listing alone leaves the formats empty. Ask while the context is
        // still open; a device that does not answer stays unknown.
        for (auto &info : infos)
        {
            ma_device_info detailed;
            if (ma_context_get_device_info(&context, ma_device_type_capture,
                                           &info.id,
                                           &detailed) == MA_SUCCESS)
            {
                info.nativeDataFormatCount = detailed.nativeDataFormatCount;
                memcpy(info.nativeDataFormats, detailed.nativeDataFormats,
                       sizeof(info.nativeDataFormats));
            }
        }
    }
#endif
    // Nothing below throws once a name is allocated.
    result.reserve(infos.size());
    for (size_t i = 0; i < infos.size(); ++i)
    {
        CaptureDevice device;
        device.name = fork_strdup(infos[i].name);
        device.isDefault = infos[i].isDefault;
        device.id = static_cast<unsigned int>(i);
        device.deviceId = infos[i].id;
#if !defined(MA_HAS_COREAUDIO) && !defined(__ANDROID__)
        device.backend = context.backend;
#endif
        device.nativeChannels =
            !withNativeChannels ? 0 : routed ? captureNativeChannelsUnclamped(infos[i])
                                             : captureNativeChannels(infos[i]);
        result.push_back(device);
    }
    return result;
}

uint64_t CaptureSession::nowHostTimeNanos()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

void CaptureSession::atomicMaxFloat(std::atomic<float> &target, float value)
{
    float current = target.load();
    while (value > current && !target.compare_exchange_weak(current, value))
    {
    }
}

void CaptureSession::dataCallback(ma_device *device, void *output,
                                  const void *input, ma_uint32 frameCount)
{
    (void)output;
    if (device != nullptr && device->pUserData != nullptr)
        static_cast<CaptureSession *>(device->pUserData)
            ->handleFrames(input, frameCount);
}

void CaptureSession::handleFrames(const void *input, ma_uint32 frameCount)
{
    // First of all: what is allowed later does not cover this block.
    const uint64_t monitorPermit = CaptureMonitor::permission();
    SOLOUD_TEST_BARRIER(captureInputArrived);
    // Pause: counted before mPaused is read, so pause() either sees this
    // callback in flight or the callback sees the flag.
    struct InFlight
    {
        std::atomic<int> &count;
        explicit InFlight(std::atomic<int> &c) : count(c) { count.fetch_add(1); }
        ~InFlight() { count.fetch_sub(1); }
    } inFlight(mCallbacksInFlight);
    if (mPaused.load())
        return;
    const unsigned activeCount = mActiveLaneCount.load(std::memory_order_acquire);
    if (!activeCount || !mRecording || !input || !frameCount)
        return;
    // One reading of when this buffer reached the callback, used for every
    // time this buffer reports.
    const uint64_t arrivalHostTimeNanos = nowHostTimeNanos();
    if (mAwaitingResumeInput.load(std::memory_order_relaxed))
    {
        mResumeFirstInputHostTimeNanos.store(arrivalHostTimeNanos);
        mAwaitingResumeInput.store(false);
    }
    uint64_t expected = 0;
    const uint64_t currentFrame = mFrameCount.load();
    if (mFirstInputHostTimeNanos.compare_exchange_strong(
            expected, arrivalHostTimeNanos))
        mFirstInputFrameIndex.store(currentFrame);

    float peaks[kStudioMaxCaptureLanes]{};
    double squares[kStudioMaxCaptureLanes]{};
    const float *source = static_cast<const float *>(input);
    for (size_t remaining = frameCount; remaining > 0;)
    {
        const size_t chunk = std::min(remaining, mChunkFrames);
        const bool mix = activeCount > 1 && CaptureMonitor::isPermitActive(monitorPermit);
        if (mix)
            std::fill_n(mMonitorBuffer.data(), chunk * mMonitorChannels, 0.0f);
        for (unsigned n = 0; n < activeCount; ++n)
        {
            auto &lane = mLaneSlots[n];
            auto &peak = peaks[n];
            auto &sumSquares = squares[n];
            const size_t count = chunk * lane.channels;
            const float *samples = source;
            if (mDeviceChannels != lane.channels || lane.firstChannel != 0)
            {
                for (size_t frame = 0; frame < chunk; ++frame)
                    for (unsigned int ch = 0; ch < lane.channels; ++ch)
                        lane.workBuffer[frame * lane.channels + ch] =
                            source[frame * mDeviceChannels + lane.firstChannel + ch] * lane.inputGain;
                samples = lane.workBuffer.data();
            }
            else if (lane.inputGain != 1.0f)
            {
                applyCaptureGain(source, count, lane.inputGain, lane.workBuffer.data());
                samples = lane.workBuffer.data();
            }
            for (size_t i = 0; i < count; ++i)
            {
                peak = std::max(peak, std::fabs(samples[i]));
                sumSquares += static_cast<double>(samples[i]) * samples[i];
            }
            if (!mListenOnly)
                lane.writer.enqueue(samples, static_cast<ma_uint32>(chunk));
            if (activeCount == 1)
                CaptureMonitor::push(monitorPermit, samples, static_cast<ma_uint32>(chunk), lane.channels);
            else if (mix)
                for (size_t f = 0; f < chunk; ++f)
                    for (unsigned ch = 0; ch < mMonitorChannels; ++ch)
                        mMonitorBuffer[f * mMonitorChannels + ch] +=
                            samples[f * lane.channels + (lane.channels == 1 ? 0 : ch)] * mMonitorScale;
        }
        if (mix)
            CaptureMonitor::push(monitorPermit, mMonitorBuffer.data(), chunk, mMonitorChannels);
        remaining -= chunk;
        source += chunk * mDeviceChannels;
    }
    for (unsigned n = 0; n < activeCount; ++n)
    {
        auto &lane = mLaneSlots[n];
        const float peak = peaks[n];
        const double sumSquares = squares[n];
        const float rms = static_cast<float>(std::sqrt(
            sumSquares / (static_cast<double>(frameCount) * lane.channels)));
        lane.currentPeak.store(peak);
        lane.currentRms.store(rms);
        atomicMaxFloat(lane.peakSinceLastRead, peak);
        atomicMaxFloat(lane.heldPeak, peak);
    }
    const uint64_t endFrame = mFrameCount.fetch_add(frameCount) + frameCount;
    publishLastInputBuffer(endFrame, arrivalHostTimeNanos);
}

// Writer side of the sequence lock (see capture_session.h). Called only from
// the capture callback, or from reset() once the callback can no longer run,
// so there is never a second writer. Lock-free and wait-free.
void CaptureSession::publishLastInputBuffer(uint64_t endFrame,
                                            uint64_t hostTimeNanos)
{
    const uint64_t seq =
        mLastInputBufferSeq.load(std::memory_order_relaxed);
    mLastInputBufferSeq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    mLastInputBufferEndFrame.store(endFrame, std::memory_order_relaxed);
    mLastInputBufferHostTimeNanos.store(hostTimeNanos,
                                        std::memory_order_relaxed);
    mLastInputBufferSeq.store(seq + 2, std::memory_order_release);
}

// Reader side: retry while a write is under way or happened meanwhile. The
// write is two stores, so a retry is rare and the next try almost always
// succeeds. Should every try fail, both are reported as 0 (not known yet),
// never a frame from one buffer with the time of another.
void CaptureSession::readLastInputBuffer(uint64_t *endFrame,
                                         uint64_t *hostTimeNanos) const
{
    constexpr int maxAttempts = 1000;
    for (int attempt = 0; attempt < maxAttempts; ++attempt)
    {
        const uint64_t before =
            mLastInputBufferSeq.load(std::memory_order_acquire);
        if ((before & 1) == 0)
        {
            const uint64_t frame =
                mLastInputBufferEndFrame.load(std::memory_order_relaxed);
            const uint64_t time =
                mLastInputBufferHostTimeNanos.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (mLastInputBufferSeq.load(std::memory_order_relaxed) == before)
            {
                *endFrame = frame;
                *hostTimeNanos = time;
                return;
            }
        }
        std::this_thread::yield();
    }
    *endFrame = 0;
    *hostTimeNanos = 0;
}

PlayerErrors CaptureSession::start(
    const std::string &filePath, unsigned int sampleRate,
    unsigned int channels, unsigned int bufferSizeFrames, float inputGainDb,
    int captureDeviceID, const std::string &mirrorFilePath,
    const CaptureFormat &format, CaptureStartInfo *info)
{
    if (!mPlayer.mInited)
        return backendNotInited;
    if (mRecording)
        return playerAlreadyInited;
    if ((!format.listenOnly && filePath.empty()) || sampleRate == 0 ||
        !validCaptureRoute(channels, format.inputChannelOffset) ||
        (format.strict && !std::isfinite(inputGainDb)) ||
        bufferSizeFrames == 0 || bufferSizeFrames > kStudioMaxCaptureBufferFrames ||
        info == nullptr)
        return invalidParameter;
    if (format.strict && !format.listenOnly)
    {
        const PlayerErrors formatResult = validateCaptureFormat(
            format, sampleRate, channels, filePath, mirrorFilePath);
        if (formatResult != noError)
            return formatResult;
    }

    const auto undo = [this] { abandon(); };
    Rollback<decltype(undo)> rollback(undo);
    const CaptureLaneConfig lane{filePath, mirrorFilePath, channels,
                                 format.inputChannelOffset, inputGainDb};
    const auto result = open(&lane, 1, sampleRate, bufferSizeFrames, captureDeviceID,
                             format, info, false);
    if (result == noError)
        rollback.dismiss();
    return result;
}

PlayerErrors CaptureSession::startMulti(const CaptureLaneConfig *lanes, unsigned count,
        unsigned sampleRate, unsigned bufferSizeFrames, int captureDeviceID,
        const CaptureFormat &format, CaptureStartInfo *info)
{
    if (!mPlayer.mInited)
        return backendNotInited;
    if (mRecording)
        return playerAlreadyInited;
    if (!lanes || !info || !count || count > kStudioMaxCaptureLanes ||
        !sampleRate || !bufferSizeFrames || bufferSizeFrames > kStudioMaxCaptureBufferFrames)
        return invalidParameter;
    const auto undo = [this] { abandon(); };
    Rollback<decltype(undo)> rollback(undo);
    auto strict = format;
    strict.strict = true;
    const auto result = open(lanes, count, sampleRate, bufferSizeFrames,
                             captureDeviceID, strict, info, true);
    if (result == noError)
        rollback.dismiss();
    return result;
}

PlayerErrors CaptureSession::open(const CaptureLaneConfig *lanes, unsigned count,
        unsigned sampleRate, unsigned bufferSizeFrames, int captureDeviceID,
        const CaptureFormat &format, CaptureStartInfo *info, bool multi)
{
    mListenOnly = format.listenOnly;
    unsigned totalChannels = 0;
    mChunkFrames = std::max<size_t>(bufferSizeFrames, 4096);
    for (unsigned i = 0; i < count; ++i)
    {
        const auto &cfg = lanes[i];
        auto &lane = mLaneSlots[i];
        ++mPreparedLaneCount;
        lane.writer.resetStats();
        lane.mirror.resetHealth();
        lane.channels = cfg.channels;
        lane.firstChannel = cfg.offset < 0 ? 0 : cfg.offset;
        lane.inputGain = std::pow(10.0f, cfg.gainDb / 20.0f);
        if (multi && (cfg.offset < 0 || !validCaptureRoute(cfg.channels, cfg.offset) ||
                      !finiteGain(cfg.gainDb) || !finiteGain(lane.inputGain) ||
                      lane.inputGain < 0))
            return invalidParameter;
        if (cfg.offset < 0 && std::fabs(lane.inputGain - 1.0f) < 0.0001f)
            lane.inputGain = 1.0f;
        totalChannels += cfg.channels;
        mMonitorChannels = std::max(mMonitorChannels, cfg.channels);
        if (mListenOnly || !format.strict)
            continue;
        const auto error = validateCaptureFormat(format, sampleRate, cfg.channels,
                                                 cfg.path, cfg.mirrorPath);
        if (error != noError)
            return error;
        if (!captureFilesAreNew(cfg.path, cfg.mirrorPath, format) ||
            (multi && cfg.path == cfg.mirrorPath))
            return invalidParameter;
        for (unsigned j = 0; j < i; ++j)
            if (cfg.path == lanes[j].path || cfg.path == lanes[j].mirrorPath ||
                (!cfg.mirrorPath.empty() && (cfg.mirrorPath == lanes[j].path ||
                                            cfg.mirrorPath == lanes[j].mirrorPath)))
                return invalidParameter;
    }
    // Divide before multiplying by the frame count to avoid overflow.
    const uint64_t desired = std::max<uint64_t>(64ULL * bufferSizeFrames, 2ULL * sampleRate);
    const uint64_t capacity = std::min(desired, kStudioMaxTotalCaptureRingBytes /
                                                (totalChannels * sizeof(float)));
    if (multi && (capacity < std::max<uint64_t>(4ULL * bufferSizeFrames, sampleRate / 2) ||
                  mChunkFrames > SIZE_MAX / sizeof(float) / (totalChannels + mMonitorChannels)))
        return outOfMemory;
    const auto deviceError = openInputDevice(lanes, count, sampleRate, bufferSizeFrames,
                                              captureDeviceID, format, multi);
    if (deviceError != noError)
        return deviceError;
    mSampleRate = mDevice.sampleRate;
    mDeviceChannels = mDevice.capture.channels;
    mMonitorScale = 1.0f / std::sqrt(static_cast<float>(count));
    if (count > 1)
        mMonitorBuffer.resize(mChunkFrames * mMonitorChannels);
    const double periodsRatio =
        mDevice.capture.internalSampleRate == 0
            ? 1.0
            : static_cast<double>(mSampleRate) /
                  mDevice.capture.internalSampleRate;
    CaptureMonitor::setInput(
        mSampleRate, bufferSizeFrames,
        static_cast<uint32_t>(std::ceil(
            mDevice.capture.internalPeriodSizeInFrames * periodsRatio)), count > 1);
    mWavBitsPerSample = format.wavBitsPerSample;
    const auto fileError = prepareLanes(lanes, count, bufferSizeFrames, format,
                                        multi ? capacity : 0, info);
    if (fileError != noError)
        return fileError;

    mSessionStartHostTimeNanos = nowHostTimeNanos();
    mRecording = true;
    mActiveLaneCount.store(count, std::memory_order_release);
    if (ma_device_start(&mDevice) != MA_SUCCESS)
        return unknownError;
    // Odd publishes this session's counts, all zero for listening.
    mHealthGeneration.fetch_add(1, std::memory_order_release);

    mStartHostTimeNanos = nowHostTimeNanos();
    for (unsigned i = 0; i < count; ++i)
    {
        info[i].sampleRate = mSampleRate;
        info[i].channels = lanes[i].channels;
        info[i].sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
        info[i].captureStartHostTimeNanos = mStartHostTimeNanos;
    }
    return noError;
}

PlayerErrors CaptureSession::openInputDevice(const CaptureLaneConfig *lanes, unsigned count,
        unsigned sampleRate, unsigned bufferSizeFrames, int captureDeviceID,
        const CaptureFormat &format, bool multi)
{
    const unsigned channels = lanes[0].channels;
    const bool routed = lanes[0].offset >= 0;
    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = routed ? 0 : channels;
    config.sampleRate = sampleRate;
    config.periodSizeInFrames = bufferSizeFrames;
    config.dataCallback = dataCallback;
    config.pUserData = this;
    CaptureDevice selected{};
    const char *uid = format.expectedDeviceUid;
    const bool matchUid = uid && *uid;
    if (captureDeviceID >= 0 || matchUid)
    {
        auto devices = listDevices(false);
        const auto cleanup = [&devices] {
            for (auto &device : devices)
                free(device.name);
        };
        const Rollback<decltype(cleanup)> guard(cleanup);
        size_t index = static_cast<size_t>(captureDeviceID);
        if (matchUid)
        {
            if (index >= devices.size() || captureDeviceUid(devices[index].deviceId) != uid)
            {
                index = 0;
                while (index < devices.size() && captureDeviceUid(devices[index].deviceId) != uid)
                    ++index;
                if (index == devices.size())
                    return captureDeviceNotFound;
            }
        }
        else if (index >= devices.size())
            return invalidParameter;
        selected.deviceId = devices[index].deviceId;
        selected.backend = devices[index].backend;
        config.capture.pDeviceID = &selected.deviceId;
    }

#if defined(MA_HAS_COREAUDIO) || defined(__ANDROID__)
    if (multi && SoLoud::context.backend == ma_backend_null)
        return captureDeviceNotFound;
    const ma_result initResult =
        ma_device_init(&SoLoud::context, &config, &mDevice);
#else
    // Choose the capture backend as listDevices does, but leave pDeviceID
    // null for a default request. Some backends never mark a default input.
    if (multi && !config.capture.pDeviceID)
    {
        ma_context context;
        if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS)
            return captureDeviceNotFound;
        selected.backend = context.backend;
        (void)ma_context_uninit(&context);
    }
    // A null context retries every backend, even the silent null device,
    // after a failed open. For a UID, allow exactly the enumerated backend.
    // init_ex owns the context and frees it on failure or device uninit.
    if ((multi || matchUid) && selected.backend == ma_backend_null)
        return captureDeviceNotFound;
    const ma_result initResult = (multi || matchUid)
        ? ma_device_init_ex(&selected.backend, 1, nullptr, &config, &mDevice)
        : ma_device_init(nullptr, &config, &mDevice);
#endif
    if ((multi || matchUid) && (initResult == MA_NO_DEVICE || initResult == MA_DOES_NOT_EXIST))
        return captureDeviceNotFound;
    if (initResult != MA_SUCCESS)
        return unknownError;
    mDeviceInitialized = true;

    if (routed)
    {
        const auto hardware = captureHardwareChannelsV3(&mDevice);
        for (unsigned i = 0; i < count; ++i)
            if (!captureDeviceDeliversRouted(mDevice, sampleRate, lanes[i].channels,
                                             hardware, lanes[i].offset))
                return audioFormatNotSupported;
    }
    // Legacy mono always uses the first (possibly mixed) callback channel.
    if (!routed && format.strict &&
        !captureDeviceDelivers(
            mDevice, sampleRate, channels,
            channels > 1 ? captureHardwareChannels(&mDevice) : 0))
        return audioFormatNotSupported;

    return noError;
}

PlayerErrors CaptureSession::prepareLanes(const CaptureLaneConfig *lanes, unsigned count,
        unsigned bufferSizeFrames, const CaptureFormat &format, uint64_t capacity,
        CaptureStartInfo *info)
{
    for (unsigned i = 0; i < count; ++i)
    {
        auto &lane = mLaneSlots[i];
        const auto &filePath = lanes[i].path;
        const auto &mirrorFilePath = lanes[i].mirrorPath;
        const auto channels = lane.channels;
        lane.workBuffer.resize(mChunkFrames * channels);
        unsigned int mirrorFormat = captureMirrorNone;
        bool mirrorActive = false;
        if (!mListenOnly)
        {
            if (format.strict)
            {
                const PlayerErrors created = createCaptureWav(
                    filePath, mirrorFilePath, format, &lane.file, &lane.wavPin);
                if (created != noError)
                    return created;
            }
            else
            {
                lane.file = createStudioFile(filePath, studioFileReplace, &lane.wavPin);
                if (lane.file == nullptr)
                    return fileLoadFailed;
            }
            if (!writeCaptureWavHeader(lane.file, mSampleRate, channels,
                                       format.wavBitsPerSample))
                return fileLoadFailed;
            // The first exports overwrite an existing mirror, but never the take
            // itself: without a path the mirror fails and the WAV records alone.
            const bool mirrorIsWav =
                !format.strict && isSameStudioFile(mirrorFilePath, filePath);
            if (capacity && format.mirrorFormat != captureMirrorNone)
            {
                if (studioFileExists(mirrorFilePath))
                    return invalidParameter;
                for (unsigned j = 0; j <= i; ++j)
                    if (isSameStudioFile(mirrorFilePath, lanes[j].path) ||
                        (j < i && isSameStudioFile(mirrorFilePath, lanes[j].mirrorPath)))
                        return invalidParameter;
            }
            const CaptureMirrorStatus mirrorStatus =
                lane.mirror.prepare(mirrorIsWav ? std::string() : mirrorFilePath, format,
                                mSampleRate, lane.channels);
            if (format.strict && strictMirrorError(mirrorStatus) != noError)
                return strictMirrorError(mirrorStatus);
            // Read before the writer thread starts: from then on the mirror is its.
            mirrorFormat = lane.mirror.format();
            mirrorActive = lane.mirror.active() && !lane.mirror.failed();
            // Only running out of memory or threads stops the writer from starting.
            if (!lane.writer.start(lane.file, mSampleRate, lane.channels, bufferSizeFrames,
                               &lane.mirror, mWavBitsPerSample, capacity))
                return format.strict ? outOfMemory : unknownError;
        }

        info[i].mirrorFormat = mirrorFormat;
        info[i].mirrorActive = mirrorActive;
    }
    return noError;
}

PlayerErrors CaptureSession::startAndPlay(
    const std::string &filePath, unsigned int soundHash, unsigned int busId,
    unsigned int sampleRate, unsigned int channels,
    unsigned int bufferSizeFrames, float volume, float pan,
    double startAtSeconds, bool looping, double loopingStartAt,
    float inputGainDb, int captureDeviceID,
    const std::string &mirrorFilePath, const CaptureFormat &format,
    CapturePlaybackStartInfo *info)
{
    if (info == nullptr)
        return nullPointer;
    if (startAtSeconds < 0 || loopingStartAt < 0)
        return invalidParameter;
    CaptureStartInfo captureInfo;
    PlayerErrors result =
        start(filePath, sampleRate, channels, bufferSizeFrames, inputGainDb,
              captureDeviceID, mirrorFilePath, format, &captureInfo);
    if (result != noError)
        return result;
    unsigned int handle = 0;
    const auto undo = [this, &handle]
    {
        try
        {
            if (handle != 0)
                mPlayer.stop(handle);
        }
        catch (...)
        {
        }
        abandon();
    };
    Rollback<decltype(undo)> rollback(undo);
    result = mPlayer.play(soundHash, handle, busId, volume, pan, true, looping,
                          loopingStartAt);
    if (result != noError)
        return result;
    if (startAtSeconds > 0)
    {
        result = mPlayer.seek(handle, static_cast<float>(startAtSeconds));
        if (result != noError)
            return result;
    }
    // The voice can be gone by now, for example when its sound was disposed.
    result = mPlayer.setPause(handle, false);
    if (result != noError)
        return result;
    info->handle = handle;
    info->sampleRate = captureInfo.sampleRate;
    info->channels = captureInfo.channels;
    info->sessionStartHostTimeNanos =
        captureInfo.sessionStartHostTimeNanos;
    info->captureStartHostTimeNanos =
        captureInfo.captureStartHostTimeNanos;
    info->playbackStartHostTimeNanos = nowHostTimeNanos();
    info->mirrorFormat = captureInfo.mirrorFormat;
    info->mirrorActive = captureInfo.mirrorActive;
    rollback.dismiss();
    return noError;
}

PlayerErrors CaptureSession::stop(CaptureStopInfo *info)
{
    if (!mRecording || mActiveLaneCount.load() != 1)
        return invalidParameter;
    if (!info)
        return nullPointer;
    CaptureBatch<CaptureStopInfo> result;
    const auto error = stopMulti(1, &result);
    *info = result.lanes[0];
    return error;
}

PlayerErrors CaptureSession::stopMulti(unsigned capacity, CaptureBatch<CaptureStopInfo> *out)
{
    const auto count = mActiveLaneCount.load();
    if (!out || !mRecording || !count || capacity < count)
        return invalidParameter;
    withdrawHealth();
    const bool deviceStopFailed = ma_device_stop(&mDevice) != MA_SUCCESS;
    const uint64_t stopTime = nowHostTimeNanos();
    ma_device_uninit(&mDevice);
    out->count = count;
    out->frames = mFrameCount.load();
    for (unsigned i = 0; i < count; ++i)
    {
        auto &lane = mLaneSlots[i];
        auto *info = &out->lanes[i];
        *info = {};
        info->sampleRate = mSampleRate;
        info->channels = lane.channels;
        info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
        info->captureStartHostTimeNanos = mStartHostTimeNanos;
        info->firstInputBufferHostTimeNanos =
            mFirstInputHostTimeNanos.load();
        info->firstInputBufferFrameIndex = mFirstInputFrameIndex.load();
        info->captureStopHostTimeNanos = stopTime;
        if (mListenOnly)
        {
            info->frameCount = mFrameCount.load();
            continue;
        }
        lane.writer.stop();
        const CaptureWriterStats writerStats = lane.writer.stats();
        const uint64_t dataBytes =
            writerStats.frameCount * lane.channels * (mWavBitsPerSample / 8);
        const unsigned int mirrorFormat = lane.mirror.format();
        const uint64_t mirrorFrames = lane.mirror.frameCount();
        bool mirrorSucceeded =
            mirrorFormat != captureMirrorNone && lane.mirror.active() &&
            !lane.mirror.failed() && mirrorFrames == writerStats.frameCount;
        if (mirrorFormat != captureMirrorNone)
            mirrorSucceeded =
                lane.mirror.finish(!mirrorSucceeded) && mirrorSucceeded;
        const bool wavFinalized = finalizeCaptureWav(lane.file, dataBytes, writerStats.frameCount);
        const bool wavClosed = fclose(lane.file) == 0;

        info->frameCount = writerStats.frameCount;
        info->mirrorFormat = mirrorFormat;
        info->mirrorSucceeded = mirrorSucceeded;
        info->mirrorFrameCount = mirrorFrames;
        info->writerOverflowFrames = writerStats.overflowFrames;
        info->writerSilenceFrames = writerStats.silenceFrames;
        info->writerFailed = writerStats.failed || deviceStopFailed ||
                             !wavFinalized || !wavClosed;
    }
    const bool failed = mListenOnly && deviceStopFailed;
    reset();
    return failed ? unknownError : noError;
}

PlayerErrors CaptureSession::cancel()
{
    if (!mRecording && !mDeviceInitialized && !mPreparedLaneCount)
        return noError;
    abandon();
    return noError;
}

void CaptureSession::withdrawHealth() noexcept
{
    if ((mHealthGeneration.load() & 1) == 0)
        return;
    mHealthGeneration.fetch_add(1);
    // After the line above: monitoring is allowed only while a take runs, so
    // from here on nothing can allow the new generation without a new take.
    CaptureMonitor::revoke();
}

void CaptureSession::abandon() noexcept
{
    withdrawHealth();
    // The device first: from then on nothing calls back or enqueues. The files
    // are closed before they are deleted, which Windows needs.
    if (mDeviceInitialized)
    {
        ma_device_stop(&mDevice);
        ma_device_uninit(&mDevice);
    }
    for (unsigned i = 0; !mListenOnly && i < mPreparedLaneCount; ++i)
    {
        auto &lane = mLaneSlots[i];
        lane.writer.stop();
        if (lane.file)
            fclose(lane.file);
        lane.mirror.finish(true);
        lane.wavPin.remove();
    }
    reset();
}

bool CaptureSession::isRecording() const
{
    return mRecording;
}

PlayerErrors CaptureSession::clockSnapshot(CaptureClockInfo *info) const
{
    if (!mRecording || info == nullptr)
        return invalidParameter;
    // The last buffer first, then the read time and the frame count: the
    // callback moves mFrameCount before it publishes the buffer and reads
    // the buffer's time before both, so this order keeps
    // lastInputBufferEndFrame <= inputDeviceFrame and
    // lastInputBufferHostTimeNanos <= hostTimeNanos.
    readLastInputBuffer(&info->lastInputBufferEndFrame,
                        &info->lastInputBufferHostTimeNanos);
    info->hostTimeNanos = nowHostTimeNanos();
    info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
    info->sampleRate = mSampleRate;
    info->inputDeviceFrame = mFrameCount.load();
    const bool paused = mPaused.load();
    info->paused = paused;
    info->pausedNanos =
        mFinishedPausesNanos +
        (paused && info->hostTimeNanos > mPauseHostTimeNanos
             ? info->hostTimeNanos - mPauseHostTimeNanos
             : 0);
    info->pauseCount = mPauseCount;
    info->lastPauseHostTimeNanos = mPauseHostTimeNanos;
    info->lastResumeHostTimeNanos = mResumeHostTimeNanos;
    info->lastResumeFirstInputHostTimeNanos =
        mResumeFirstInputHostTimeNanos.load();
    return noError;
}

PlayerErrors CaptureSession::levelSnapshot(CaptureLevelInfo *info)
{
    CaptureBatch<CaptureLevelInfo> batch;
    if (!info || levelsMulti(1, &batch) != noError)
        return invalidParameter;
    *info = batch.lanes[0];
    return noError;
}

PlayerErrors CaptureSession::levelsMulti(unsigned capacity, CaptureBatch<CaptureLevelInfo> *out)
{
    const auto count = mActiveLaneCount.load();
    if (!out || !count || capacity < count)
        return invalidParameter;
    out->count = count;
    out->frames = mFrameCount.load();
    for (unsigned i = 0; i < count; ++i)
    {
        auto &lane = mLaneSlots[i];
        auto *info = &out->lanes[i];
        const float peak = lane.currentPeak.load();
        const float intervalPeak = lane.peakSinceLastRead.exchange(0.0f);
        info->currentPeak = peak;
        info->currentRms = lane.currentRms.load();
        info->peakSinceLastRead = intervalPeak > 0.0f ? intervalPeak : peak;
        info->heldPeak = lane.heldPeak.load();
        info->frameCount = out->frames;
    }
    return noError;
}

PlayerErrors CaptureSession::healthSnapshot(CaptureHealthInfo *info) const
{
    CaptureBatch<CaptureHealthInfo> batch;
    if (!info || healthSnapshotMulti(1, &batch) != noError)
        return invalidParameter;
    *info = batch.lanes[0];
    return noError;
}

PlayerErrors CaptureSession::healthSnapshotMulti(unsigned capacity,
    CaptureBatch<CaptureHealthInfo> *out) const
{
    const auto generation = mHealthGeneration.load(std::memory_order_acquire);
    if (!out || !(generation & 1))
        return invalidParameter;
    const auto count = mActiveLaneCount.load(std::memory_order_acquire);
    if (!count || capacity < count)
        return invalidParameter;
    CaptureBatch<CaptureHealthInfo> snapshot;
    snapshot.count = count;
    for (unsigned i = 0; i < count; ++i)
    {
        const auto writer = mLaneSlots[i].writer.stats();
        const auto mirror = mLaneSlots[i].mirror.health();
        auto *info = &snapshot.lanes[i];
        info->writtenFrames = writer.frameCount;
        info->overflowFrames = writer.overflowFrames;
        info->silenceFrames = writer.silenceFrames;
        info->writerFailed = writer.failed;
        info->mirrorActive = mirror.active;
        info->mirrorFailed = mirror.failed;
    }
    if (mHealthGeneration.load(std::memory_order_acquire) != generation)
        return invalidParameter;
    *out = snapshot;
    return noError;
}

// Read on the thread that starts and stops the session (the Dart isolate),
// like the other snapshots, so the device cannot be torn down meanwhile.
double CaptureSession::inputLatencySeconds() const
{
    if (!mRecording || !mDeviceInitialized)
        return 0.0;
    return SoLoud::miniaudio_getCaptureInputLatency(
        const_cast<ma_device *>(&mDevice));
}

CaptureControlResult CaptureSession::pause(CapturePauseInfo *info)
{
    if (mActiveLaneCount.load() > 1)
        return captureControlInvalidParameter;
    CaptureBatch<CapturePauseInfo> batch;
    const auto result = pauseMulti(1, info ? &batch : nullptr);
    if (result == captureControlOk)
        *info = batch.lanes[0];
    return result;
}

CaptureControlResult CaptureSession::pauseMulti(unsigned capacity,
    CaptureBatch<CapturePauseInfo> *out)
{
    if (!mPlayer.mInited)
        return captureControlBackendNotInitialized;
    if (!out)
        return captureControlNullPointer;
    if (mListenOnly || !mRecording || !mDeviceInitialized)
        return captureControlNotRecording;
    if (mPaused.load())
        return captureControlAlreadyPaused;
    const auto count = mActiveLaneCount.load();
    if (!count || capacity < count)
        return captureControlInvalidParameter;

    // From here on no input is kept. Wait out a callback that read the flag
    // before it was set; callbacks are short and never wait on this thread.
    const uint64_t pauseTime = nowHostTimeNanos();
    CaptureMonitor::hold(CaptureMonitor::kCapturePaused);
    mPaused.store(true);
    while (mCallbacksInFlight.load() != 0)
        std::this_thread::yield();
    mAwaitingResumeInput.store(false);

    // Release the microphone. This stops only the capture device, never the
    // engine's playback device; it returns once the last callback is done.
    // If it fails, the device keeps running and its input is dropped.
    const bool deviceStopped = ma_device_stop(&mDevice) == MA_SUCCESS;
    if (deviceStopped)
    {
        // miniaudio keeps a part-filled period of input (and the converter's
        // history) across a stop and would hand it to the first callback
        // after Resume, ahead of the new stretch. The device thread is idle
        // now, so drop it: those frames come after the press of Pause.
        mDevice.capture.intermediaryBufferLen = 0;
        ma_data_converter_reset(&mDevice.capture.converter);
    }

    uint64_t requests[kStudioMaxCaptureLanes];
    for (unsigned i = 0; i < count; ++i)
    {
        auto &lane = mLaneSlots[i];
        lane.currentPeak.store(0);
        lane.currentRms.store(0);
        lane.peakSinceLastRead.store(0);
    }
    for (unsigned i = 0; i < count; ++i)
        requests[i] = mLaneSlots[i].writer.requestPauseFlush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    mPauseHostTimeNanos = pauseTime;
    ++mPauseCount;
    out->count = count;
    for (unsigned i = 0; i < count; ++i)
    {
        auto &writer = mLaneSlots[i].writer;
        const auto flush = writer.collectPauseFlush(requests[i], deadline);
        const auto writerStats = writer.stats();
        auto *info = &out->lanes[i];
        info->pauseHostTimeNanos = pauseTime;
        info->takeFrameCount = mFrameCount.load();
        info->fileFrameCount = flush.fileFrameCount;
        info->mirrorFrameCount = flush.mirrorFrameCount;
        info->writerOverflowFrames = writerStats.overflowFrames;
        info->writerSilenceFrames = writerStats.silenceFrames;
        info->writerFailed = writerStats.failed;
        info->flushed = flush.flushed;
        info->inputDeviceStopped = deviceStopped;
    }
    return captureControlOk;
}

CaptureControlResult CaptureSession::resume(CaptureResumeInfo *info)
{
    if (!mPlayer.mInited)
        return captureControlBackendNotInitialized;
    if (info == nullptr)
        return captureControlNullPointer;
    if (mListenOnly || !mRecording || !mDeviceInitialized || mLaneSlots[0].file == nullptr)
        return captureControlNotRecording;
    if (!mPaused.load())
        return captureControlNotPaused;

    const uint64_t resumeTime = nowHostTimeNanos();
    // No input is kept while paused, so this is where the new stretch
    // starts. Read it before input is let in: a callback can run before
    // ma_device_start() returns.
    const uint64_t resumeFrame = mFrameCount.load();
    mResumeFirstInputHostTimeNanos.store(0);
    mAwaitingResumeInput.store(true);
    mPaused.store(false);
    // Usually stopped at pause; it may also still run (stopping failed) or
    // have been stopped by the system meanwhile (an iOS interruption).
    bool deviceStarted = false;
    if (!ma_device_is_started(&mDevice))
    {
        if (ma_device_start(&mDevice) != MA_SUCCESS)
        {
            mPaused.store(true);
            mAwaitingResumeInput.store(false);
            return captureControlDeviceFailed;
        }
        deviceStarted = true;
    }

    mFinishedPausesNanos += resumeTime - mPauseHostTimeNanos;
    mResumeHostTimeNanos = resumeTime;
    info->resumeHostTimeNanos = resumeTime;
    info->resumeFrameIndex = resumeFrame;
    info->pausedNanos = mFinishedPausesNanos;
    info->inputDeviceStarted = deviceStarted;
    CaptureMonitor::release(CaptureMonitor::kCapturePaused);
    return captureControlOk;
}

void CaptureSession::reset()
{
    withdrawHealth();
    mActiveLaneCount.store(0, std::memory_order_release);
    for (unsigned i = 0; i < mPreparedLaneCount; ++i)
    {
        auto &lane = mLaneSlots[i];
        lane.writer.resetStats();
        lane.writer.releaseBuffers();
        if (mListenOnly)
            lane.mirror.resetHealth();
        else
            lane.mirror.reset();
        lane.file = nullptr;
        lane.wavPin.release();
        std::vector<float>().swap(lane.workBuffer);
        lane.currentPeak.store(0);
        lane.currentRms.store(0);
        lane.peakSinceLastRead.store(0);
        lane.heldPeak.store(0);
    }
    mPreparedLaneCount = 0;
    std::vector<float>().swap(mMonitorBuffer);
    mMonitorChannels = 0;
    mListenOnly = false;
    mDeviceInitialized = false;
    mRecording = false;
    mSampleRate = 0;
    mWavBitsPerSample = 32;
    mSessionStartHostTimeNanos = 0;
    mStartHostTimeNanos = 0;
    mDeviceChannels = 0;
    mChunkFrames = 0;
    mFrameCount.store(0);
    publishLastInputBuffer(0, 0);
    mFirstInputHostTimeNanos.store(0);
    mFirstInputFrameIndex.store(0);
    if (mPaused.exchange(false))
        CaptureMonitor::release(CaptureMonitor::kCapturePaused);
    mAwaitingResumeInput.store(false);
    mResumeFirstInputHostTimeNanos.store(0);
    mPauseHostTimeNanos = 0;
    mResumeHostTimeNanos = 0;
    mFinishedPausesNanos = 0;
    mPauseCount = 0;
}

std::vector<CaptureDevice> Player::listCaptureDevices(bool withNativeChannels, bool routed)
{
    return CaptureSession::listDevices(withNativeChannels, routed);
}

PlayerErrors Player::startCapture(
    const std::string &filePath, unsigned int sampleRate,
    unsigned int channels, unsigned int bufferSizeFrames, float inputGainDb,
    int captureDeviceID, const std::string &mirrorFilePath,
    const CaptureFormat &format, CaptureStartInfo *info)
{
    return mCaptureSession->start(
        filePath, sampleRate, channels, bufferSizeFrames, inputGainDb,
        captureDeviceID, mirrorFilePath, format, info);
}

PlayerErrors Player::startCaptureAndPlay(
    const std::string &filePath, unsigned int soundHash, unsigned int busId,
    unsigned int sampleRate, unsigned int channels,
    unsigned int bufferSizeFrames, float volume, float pan,
    double startAtSeconds, bool looping, double loopingStartAt,
    float inputGainDb, int captureDeviceID,
    const std::string &mirrorFilePath, const CaptureFormat &format,
    CapturePlaybackStartInfo *info)
{
    return mCaptureSession->startAndPlay(
        filePath, soundHash, busId, sampleRate, channels, bufferSizeFrames,
        volume, pan, startAtSeconds, looping, loopingStartAt, inputGainDb,
        captureDeviceID, mirrorFilePath, format, info);
}

PlayerErrors Player::stopCapture(CaptureStopInfo *info)
{
    return mCaptureSession->stop(info);
}

PlayerErrors Player::cancelCapture()
{
    return mCaptureSession->cancel();
}

bool Player::isCaptureRecording() const
{
    return mCaptureSession->isRecording();
}

PlayerErrors Player::getCaptureClockSnapshot(CaptureClockInfo *info) const
{
    return mCaptureSession->clockSnapshot(info);
}

PlayerErrors Player::getCaptureLevelSnapshot(CaptureLevelInfo *info)
{
    return mCaptureSession->levelSnapshot(info);
}

PlayerErrors Player::getCaptureHealth(CaptureHealthInfo *info) const
{
    return mCaptureSession->healthSnapshot(info);
}

double Player::getCaptureInputLatency() const
{
    return mCaptureSession->inputLatencySeconds();
}

CaptureControlResult Player::pauseCapture(CapturePauseInfo *info)
{
    return mCaptureSession->pause(info);
}

CaptureControlResult Player::resumeCapture(CaptureResumeInfo *info)
{
    return mCaptureSession->resume(info);
}

PlayerErrors Player::isCaptureRunningForMonitor() const
{
    return mCaptureSession->isHealthRunning() ? noError : invalidParameter;
}

PlayerErrors Player::startMulti(const CaptureLaneConfig *lanes, unsigned count,
    unsigned rate, unsigned frames, int device, const CaptureFormat &format, CaptureStartInfo *info)
{
    return mCaptureSession->startMulti(lanes, count, rate, frames, device, format, info);
}

CaptureControlResult Player::pauseMulti(unsigned capacity, CaptureBatch<CapturePauseInfo> *out)
{
    return mCaptureSession->pauseMulti(capacity, out);
}

PlayerErrors Player::stopMulti(unsigned capacity, CaptureBatch<CaptureStopInfo> *out)
{
    return mCaptureSession->stopMulti(capacity, out);
}

PlayerErrors Player::healthSnapshotMulti(unsigned capacity, CaptureBatch<CaptureHealthInfo> *out) const
{
    return mCaptureSession->healthSnapshotMulti(capacity, out);
}

PlayerErrors Player::levelsMulti(unsigned capacity, CaptureBatch<CaptureLevelInfo> *out)
{
    return mCaptureSession->levelsMulti(capacity, out);
}
