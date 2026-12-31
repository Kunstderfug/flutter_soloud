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
    if (!mRecording || (!mListenOnly && mFile == nullptr) ||
        input == nullptr || frameCount == 0)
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

    float peak = 0.0f;
    double sumSquares = 0.0;
    const float *source = static_cast<const float *>(input);
    for (size_t remaining = frameCount; remaining > 0;)
    {
        const size_t chunk = std::min(remaining, mChunkFrames);
        const size_t count = chunk * mChannels;
        const float *samples = source;
        if (mDeviceChannels != mChannels || mFirstChannel != 0)
        {
            for (size_t frame = 0; frame < chunk; ++frame)
                for (unsigned int ch = 0; ch < mChannels; ++ch)
                    mWorkBuffer[frame * mChannels + ch] =
                        source[frame * mDeviceChannels + mFirstChannel + ch] * mInputGain;
            samples = mWorkBuffer.data();
        }
        else if (mInputGain != 1.0f)
        {
            applyCaptureGain(source, count, mInputGain, mWorkBuffer.data());
            samples = mWorkBuffer.data();
        }
        for (size_t i = 0; i < count; ++i)
        {
            peak = std::max(peak, std::fabs(samples[i]));
            sumSquares += static_cast<double>(samples[i]) * samples[i];
        }
        if (!mListenOnly)
            mWriter.enqueue(samples, static_cast<ma_uint32>(chunk));
        CaptureMonitor::push(monitorPermit, samples, static_cast<ma_uint32>(chunk), mChannels);
        remaining -= chunk;
        source += chunk * mDeviceChannels;
    }
    const float rms = static_cast<float>(std::sqrt(
        sumSquares / (static_cast<double>(frameCount) * mChannels)));
    mCurrentPeak.store(peak);
    mCurrentRms.store(rms);
    atomicMaxFloat(mPeakSinceLastRead, peak);
    atomicMaxFloat(mHeldPeak, peak);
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
    const PlayerErrors result =
        open(filePath, sampleRate, channels, bufferSizeFrames, inputGainDb,
             captureDeviceID, mirrorFilePath, format, info);
    if (result == noError)
        rollback.dismiss();
    return result;
}

// Leaves the cleanup to start(): everything it acquires is in a member before
// anything else can fail or throw. The files come last: a device that cannot
// record what was asked for leaves nothing to delete.
PlayerErrors CaptureSession::open(
    const std::string &filePath, unsigned int sampleRate,
    unsigned int channels, unsigned int bufferSizeFrames, float inputGainDb,
    int captureDeviceID, const std::string &mirrorFilePath,
    const CaptureFormat &format, CaptureStartInfo *info)
{
    mListenOnly = format.listenOnly;
    // Reset while the generation is even. Listening starts neither worker,
    // so it must not rely on writer or mirror initialization for fresh stats.
    mWriter.resetStats();
    mMirror.resetHealth();
    if (!mListenOnly && format.strict && !captureFilesAreNew(filePath, mirrorFilePath, format))
        return invalidParameter;

    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    const bool routed = format.inputChannelOffset >= 0;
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
    const ma_result initResult =
        ma_device_init(&SoLoud::context, &config, &mDevice);
#else
    // A null context retries every backend, even the silent null device,
    // after a failed open. For a UID, allow exactly the enumerated backend.
    // init_ex owns the context and frees it on failure or device uninit.
    if (matchUid && selected.backend == ma_backend_null)
        return captureDeviceNotFound;
    const ma_result initResult = matchUid
        ? ma_device_init_ex(&selected.backend, 1, nullptr, &config, &mDevice)
        : ma_device_init(nullptr, &config, &mDevice);
#endif
    if (matchUid && (initResult == MA_NO_DEVICE || initResult == MA_DOES_NOT_EXIST))
        return captureDeviceNotFound;
    if (initResult != MA_SUCCESS)
        return unknownError;
    mDeviceInitialized = true;

    if (routed && !captureDeviceDeliversRouted(
            mDevice, sampleRate, channels, captureHardwareChannelsV3(&mDevice),
            format.inputChannelOffset))
        return audioFormatNotSupported;
    // Legacy mono always uses the first (possibly mixed) callback channel.
    if (!routed && format.strict &&
        !captureDeviceDelivers(
            mDevice, sampleRate, channels,
            channels > 1 ? captureHardwareChannels(&mDevice) : 0))
        return audioFormatNotSupported;

    mSampleRate = mDevice.sampleRate;
    mChannels = channels;
    mDeviceChannels = mDevice.capture.channels;
    mFirstChannel = routed ? static_cast<unsigned int>(format.inputChannelOffset) : 0;
    mChunkFrames = std::max<size_t>(bufferSizeFrames, 4096);
    if (mChunkFrames > mWorkBuffer.max_size() / mChannels)
        return outOfMemory;
    mWorkBuffer.resize(mChunkFrames * mChannels);
    const double periodsRatio =
        mDevice.capture.internalSampleRate == 0
            ? 1.0
            : static_cast<double>(mSampleRate) /
                  mDevice.capture.internalSampleRate;
    CaptureMonitor::setInput(
        mSampleRate, bufferSizeFrames,
        static_cast<uint32_t>(std::ceil(
            mDevice.capture.internalPeriodSizeInFrames * periodsRatio)));
    mWavBitsPerSample = format.wavBitsPerSample;
    mInputGain = std::pow(10.0f, inputGainDb / 20.0f);
    if (!routed && std::fabs(mInputGain - 1.0f) < 0.0001f)
        mInputGain = 1.0f;

    unsigned int mirrorFormat = captureMirrorNone;
    bool mirrorActive = false;
    if (!mListenOnly)
    {
        if (format.strict)
        {
            const PlayerErrors created = createCaptureWav(
                filePath, mirrorFilePath, format, &mFile, &mWavPin);
            if (created != noError)
                return created;
        }
        else
        {
            mFile = createStudioFile(filePath, studioFileReplace, &mWavPin);
            if (mFile == nullptr)
                return fileLoadFailed;
        }
        if (!writeCaptureWavHeader(mFile, sampleRate, channels,
                                   format.wavBitsPerSample))
            return fileLoadFailed;
        // The first exports overwrite an existing mirror, but never the take
        // itself: without a path the mirror fails and the WAV records alone.
        const bool mirrorIsWav =
            !format.strict && isSameStudioFile(mirrorFilePath, filePath);
        const CaptureMirrorStatus mirrorStatus =
            mMirror.prepare(mirrorIsWav ? std::string() : mirrorFilePath, format,
                            mSampleRate, mChannels);
        if (format.strict && strictMirrorError(mirrorStatus) != noError)
            return strictMirrorError(mirrorStatus);
        // Read before the writer thread starts: from then on the mirror is its.
        mirrorFormat = mMirror.format();
        mirrorActive = mMirror.active() && !mMirror.failed();
        // Only running out of memory or threads stops the writer from starting.
        if (!mWriter.start(mFile, mSampleRate, mChannels, bufferSizeFrames,
                           &mMirror, mWavBitsPerSample))
            return format.strict ? outOfMemory : unknownError;
    }

    mSessionStartHostTimeNanos = nowHostTimeNanos();
    mRecording = true;
    if (ma_device_start(&mDevice) != MA_SUCCESS)
        return unknownError;
    // Odd publishes this session's counts, all zero for listening.
    mHealthGeneration.fetch_add(1);

    mStartHostTimeNanos = nowHostTimeNanos();
    info->sampleRate = mSampleRate;
    info->channels = mChannels;
    info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
    info->captureStartHostTimeNanos = mStartHostTimeNanos;
    info->mirrorFormat = mirrorFormat;
    info->mirrorActive = mirrorActive;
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
    if (!mRecording || !mDeviceInitialized || (!mListenOnly && mFile == nullptr))
        return invalidParameter;
    if (info == nullptr)
        return nullPointer;

    withdrawHealth();
    const bool deviceStopFailed = ma_device_stop(&mDevice) != MA_SUCCESS;
    const uint64_t stopTime = nowHostTimeNanos();
    ma_device_uninit(&mDevice);
    *info = {};
    info->sampleRate = mSampleRate;
    info->channels = mChannels;
    info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
    info->captureStartHostTimeNanos = mStartHostTimeNanos;
    info->firstInputBufferHostTimeNanos =
        mFirstInputHostTimeNanos.load();
    info->firstInputBufferFrameIndex = mFirstInputFrameIndex.load();
    info->captureStopHostTimeNanos = stopTime;
    if (mListenOnly)
    {
        info->frameCount = mFrameCount.load();
        reset();
        return deviceStopFailed ? unknownError : noError;
    }
    mWriter.stop();
    const CaptureWriterStats writerStats = mWriter.stats();
    const uint64_t dataBytes =
        writerStats.frameCount * mChannels * (mWavBitsPerSample / 8);
    const unsigned int mirrorFormat = mMirror.format();
    const uint64_t mirrorFrames = mMirror.frameCount();
    bool mirrorSucceeded =
        mirrorFormat != captureMirrorNone && mMirror.active() &&
        !mMirror.failed() && mirrorFrames == writerStats.frameCount;
    if (mirrorFormat != captureMirrorNone)
        mirrorSucceeded =
            mMirror.finish(!mirrorSucceeded) && mirrorSucceeded;
    const bool wavFinalized = finalizeCaptureWav(mFile, dataBytes, writerStats.frameCount);
    const bool wavClosed = fclose(mFile) == 0;

    info->frameCount = writerStats.frameCount;
    info->mirrorFormat = mirrorFormat;
    info->mirrorSucceeded = mirrorSucceeded;
    info->mirrorFrameCount = mirrorFrames;
    info->writerOverflowFrames = writerStats.overflowFrames;
    info->writerSilenceFrames = writerStats.silenceFrames;
    info->writerFailed = writerStats.failed || deviceStopFailed ||
                         !wavFinalized || !wavClosed;
    reset();
    return noError;
}

PlayerErrors CaptureSession::cancel()
{
    if (!mRecording && !mDeviceInitialized && mFile == nullptr)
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
    if (!mListenOnly)
    {
        mWriter.stop();
        if (mFile != nullptr)
            fclose(mFile);
        mMirror.finish(true);
        mWavPin.remove();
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
    if (!mRecording || info == nullptr)
        return invalidParameter;
    const float peak = mCurrentPeak.load();
    const float intervalPeak = mPeakSinceLastRead.exchange(0.0f);
    info->currentPeak = peak;
    info->currentRms = mCurrentRms.load();
    info->peakSinceLastRead = intervalPeak > 0.0f ? intervalPeak : peak;
    info->heldPeak = mHeldPeak.load();
    info->frameCount = mFrameCount.load();
    return noError;
}

PlayerErrors CaptureSession::healthSnapshot(CaptureHealthInfo *info) const
{
    if (info == nullptr)
        return invalidParameter;
    // The next take clears the counts only after it changed the generation,
    // and every load here acquires. So a count that is already the next
    // take's comes with a changed generation, and nothing is mixed.
    const uint64_t generation = mHealthGeneration.load();
    if ((generation & 1) == 0)
        return invalidParameter;
    const CaptureWriterStats writer = mWriter.stats();
    const CaptureMirror::Health mirror = mMirror.health();
    if (mHealthGeneration.load() != generation)
        return invalidParameter;
    info->writtenFrames = writer.frameCount;
    info->overflowFrames = writer.overflowFrames;
    info->silenceFrames = writer.silenceFrames;
    info->writerFailed = writer.failed;
    info->mirrorActive = mirror.active;
    info->mirrorFailed = mirror.failed;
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
    if (!mPlayer.mInited)
        return captureControlBackendNotInitialized;
    if (info == nullptr)
        return captureControlNullPointer;
    if (mListenOnly || !mRecording || !mDeviceInitialized || mFile == nullptr)
        return captureControlNotRecording;
    if (mPaused.load())
        return captureControlAlreadyPaused;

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

    // Paused input has no level.
    mCurrentPeak.store(0.0f);
    mCurrentRms.store(0.0f);
    mPeakSinceLastRead.store(0.0f);

    // Nothing enqueues now, so the writer thread can write out the queue and
    // flush the WAV and the mirror. The WAV header keeps its sizes until
    // stop, as while recording.
    const CaptureFlushResult flush = mWriter.flushForPause(2000);
    const CaptureWriterStats writerStats = mWriter.stats();

    mPauseHostTimeNanos = pauseTime;
    ++mPauseCount;

    info->pauseHostTimeNanos = pauseTime;
    info->takeFrameCount = mFrameCount.load();
    info->fileFrameCount = flush.fileFrameCount;
    info->mirrorFrameCount = flush.mirrorFrameCount;
    info->writerOverflowFrames = writerStats.overflowFrames;
    info->writerSilenceFrames = writerStats.silenceFrames;
    info->writerFailed = writerStats.failed;
    info->flushed = flush.flushed;
    info->inputDeviceStopped = deviceStopped;
    return captureControlOk;
}

CaptureControlResult CaptureSession::resume(CaptureResumeInfo *info)
{
    if (!mPlayer.mInited)
        return captureControlBackendNotInitialized;
    if (info == nullptr)
        return captureControlNullPointer;
    if (mListenOnly || !mRecording || !mDeviceInitialized || mFile == nullptr)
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
    mWriter.resetStats();
    if (mListenOnly)
        mMirror.resetHealth();
    else
        mMirror.reset();
    mListenOnly = false;
    mDeviceInitialized = false;
    mRecording = false;
    mFile = nullptr;
    mWavPin.release();
    mSampleRate = 0;
    mChannels = 0;
    mWavBitsPerSample = 32;
    mSessionStartHostTimeNanos = 0;
    mStartHostTimeNanos = 0;
    mInputGain = 1.0f;
    mWorkBuffer.clear();
    mDeviceChannels = mFirstChannel = 0;
    mChunkFrames = 0;
    mFrameCount.store(0);
    publishLastInputBuffer(0, 0);
    mFirstInputHostTimeNanos.store(0);
    mFirstInputFrameIndex.store(0);
    mCurrentPeak.store(0.0f);
    mCurrentRms.store(0.0f);
    mPeakSinceLastRead.store(0.0f);
    mHeldPeak.store(0.0f);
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
