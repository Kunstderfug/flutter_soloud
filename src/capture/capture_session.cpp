#include "capture_session.h"

#include "capture_processing.h"
#include "player.h"
#include "soloud.h"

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
    ma_result miniaudio_listCaptureDevices(std::vector<ma_device_info> &aDevices);
    double miniaudio_getCaptureInputLatency(ma_device *pDevice);
}

namespace
{
    bool writeCaptureBytes(FILE *file, const void *data, size_t size)
    {
        return file != nullptr && fwrite(data, 1, size, file) == size;
    }

    bool writeCaptureU16le(FILE *file, uint16_t value)
    {
        const unsigned char bytes[2] = {
            static_cast<unsigned char>(value & 0xff),
            static_cast<unsigned char>((value >> 8) & 0xff),
        };
        return writeCaptureBytes(file, bytes, sizeof(bytes));
    }

    bool writeCaptureU32le(FILE *file, uint32_t value)
    {
        const unsigned char bytes[4] = {
            static_cast<unsigned char>(value & 0xff),
            static_cast<unsigned char>((value >> 8) & 0xff),
            static_cast<unsigned char>((value >> 16) & 0xff),
            static_cast<unsigned char>((value >> 24) & 0xff),
        };
        return writeCaptureBytes(file, bytes, sizeof(bytes));
    }

    uint32_t clampCaptureWavSize(uint64_t value)
    {
        return value > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(value);
    }
}

CaptureSession::CaptureSession(Player &player) : mPlayer(player)
{
}

CaptureSession::~CaptureSession()
{
    cancel();
}

std::vector<CaptureDevice> CaptureSession::listDevices()
{
    std::vector<CaptureDevice> result;
    std::vector<ma_device_info> infos;
#if defined(MA_HAS_COREAUDIO) || defined(__ANDROID__)
    // Capture opens on the engine's context here (see start()), so list on
    // the same context settings. On iOS a default context would set the
    // session category and deactivate the session on uninit, which stops
    // the engine's output.
    if (SoLoud::miniaudio_listCaptureDevices(infos) != MA_SUCCESS)
        return result;
#else
    // Capture opens without a context here, so list on the same default one
    // (on Linux the engine's context may use another backend).
    ma_context context;
    ma_device_info *playbackInfos;
    ma_uint32 playbackCount;
    ma_device_info *captureInfos;
    ma_uint32 captureCount;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS)
        return result;
    if (ma_context_get_devices(&context, &playbackInfos, &playbackCount,
                               &captureInfos, &captureCount) != MA_SUCCESS)
    {
        ma_context_uninit(&context);
        return result;
    }
    infos.assign(captureInfos, captureInfos + captureCount);
    ma_context_uninit(&context);
#endif
    for (size_t i = 0; i < infos.size(); ++i)
    {
        CaptureDevice device;
        device.name = fork_strdup(infos[i].name);
        device.isDefault = infos[i].isDefault;
        device.id = static_cast<unsigned int>(i);
        device.deviceId = infos[i].id;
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

bool CaptureSession::writeWavHeader(FILE *file, unsigned int sampleRate,
                                    unsigned int channels)
{
    if (file == nullptr || sampleRate == 0 || channels == 0)
        return false;
    const uint16_t blockAlign =
        static_cast<uint16_t>(channels * sizeof(float));
    return writeCaptureBytes(file, "RIFF", 4) &&
           writeCaptureU32le(file, 36) &&
           writeCaptureBytes(file, "WAVE", 4) &&
           writeCaptureBytes(file, "fmt ", 4) &&
           writeCaptureU32le(file, 16) && writeCaptureU16le(file, 3) &&
           writeCaptureU16le(file, static_cast<uint16_t>(channels)) &&
           writeCaptureU32le(file, sampleRate) &&
           writeCaptureU32le(file, sampleRate * blockAlign) &&
           writeCaptureU16le(file, blockAlign) &&
           writeCaptureU16le(file, 32) &&
           writeCaptureBytes(file, "data", 4) &&
           writeCaptureU32le(file, 0);
}

bool CaptureSession::finalizeWav(FILE *file, uint64_t dataSizeBytes)
{
    if (file == nullptr)
        return false;
    bool succeeded = fseek(file, 4, SEEK_SET) == 0;
    succeeded =
        writeCaptureU32le(file, clampCaptureWavSize(dataSizeBytes + 36)) &&
        succeeded;
    succeeded = fseek(file, 40, SEEK_SET) == 0 && succeeded;
    succeeded =
        writeCaptureU32le(file, clampCaptureWavSize(dataSizeBytes)) &&
        succeeded;
    succeeded = fseek(file, 0, SEEK_END) == 0 && succeeded;
    succeeded = fflush(file) == 0 && succeeded;
    return succeeded;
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
    if (!mRecording || mFile == nullptr || input == nullptr || frameCount == 0)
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

    const size_t sampleCount = static_cast<size_t>(frameCount) * mChannels;
    const float *samples = static_cast<const float *>(input);
    if (std::fabs(mInputGain - 1.0f) >= 0.0001f)
    {
        mGainBuffer.resize(sampleCount);
        applyCaptureGain(samples, sampleCount, mInputGain, mGainBuffer.data());
        samples = mGainBuffer.data();
    }

    float peak = 0.0f;
    double sumSquares = 0.0;
    for (size_t i = 0; i < sampleCount; ++i)
    {
        peak = std::max(peak, std::fabs(samples[i]));
        sumSquares += static_cast<double>(samples[i]) * samples[i];
    }
    mCurrentPeak.store(peak);
    mCurrentRms.store(static_cast<float>(
        std::sqrt(sumSquares / static_cast<double>(sampleCount))));
    atomicMaxFloat(mPeakSinceLastRead, peak);
    atomicMaxFloat(mHeldPeak, peak);
    mWriter.enqueue(samples, frameCount);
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
    unsigned int mirrorFormat, unsigned int mirrorBitsPerSample,
    CaptureStartInfo *info)
{
    if (!mPlayer.mInited)
        return backendNotInited;
    if (mRecording)
        return playerAlreadyInited;
    if (filePath.empty() || sampleRate == 0 || channels == 0 || channels > 2 ||
        bufferSizeFrames == 0 || info == nullptr)
        return invalidParameter;

    FILE *file = fopen(filePath.c_str(), "wb");
    if (file == nullptr)
        return fileLoadFailed;
    if (!writeWavHeader(file, sampleRate, channels))
    {
        fclose(file);
        remove(filePath.c_str());
        return fileLoadFailed;
    }

    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = channels;
    config.sampleRate = sampleRate;
    config.periodSizeInFrames = bufferSizeFrames;
    config.dataCallback = dataCallback;
    config.pUserData = this;
    ma_device_id selectedId;
    if (captureDeviceID >= 0)
    {
        auto devices = listDevices();
        if (captureDeviceID >= static_cast<int>(devices.size()))
        {
            for (auto &device : devices)
                free(device.name);
            fclose(file);
            remove(filePath.c_str());
            return invalidParameter;
        }
        selectedId = devices[captureDeviceID].deviceId;
        for (auto &device : devices)
            free(device.name);
        config.capture.pDeviceID = &selectedId;
    }

#if defined(MA_HAS_COREAUDIO) || defined(__ANDROID__)
    const ma_result initResult =
        ma_device_init(&SoLoud::context, &config, &mDevice);
#else
    const ma_result initResult = ma_device_init(nullptr, &config, &mDevice);
#endif
    if (initResult != MA_SUCCESS)
    {
        fclose(file);
        remove(filePath.c_str());
        return unknownError;
    }

    mDeviceInitialized = true;
    mFile = file;
    mFilePath = filePath;
    mSampleRate = mDevice.sampleRate;
    mChannels = mDevice.capture.channels;
    mInputGain = std::pow(10.0f, inputGainDb / 20.0f);
    if (std::fabs(mInputGain - 1.0f) >= 0.0001f)
        mGainBuffer.resize(static_cast<size_t>(bufferSizeFrames) * channels);
    mMirror.prepare(mirrorFilePath, mirrorFormat, mirrorBitsPerSample,
                    mSampleRate, mChannels);
    if (!mWriter.start(file, mSampleRate, mChannels, bufferSizeFrames,
                       &mMirror))
    {
        ma_device_uninit(&mDevice);
        mMirror.finish(true);
        fclose(file);
        remove(filePath.c_str());
        reset();
        return unknownError;
    }

    mSessionStartHostTimeNanos = nowHostTimeNanos();
    mRecording = true;
    if (ma_device_start(&mDevice) != MA_SUCCESS)
    {
        mRecording = false;
        ma_device_uninit(&mDevice);
        mWriter.stop();
        mMirror.finish(true);
        fclose(file);
        remove(filePath.c_str());
        reset();
        return unknownError;
    }

    mStartHostTimeNanos = nowHostTimeNanos();
    info->sampleRate = mSampleRate;
    info->channels = mChannels;
    info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
    info->captureStartHostTimeNanos = mStartHostTimeNanos;
    info->mirrorFormat = mMirror.format();
    info->mirrorActive = mMirror.active() && !mMirror.failed();
    return noError;
}

PlayerErrors CaptureSession::startAndPlay(
    const std::string &filePath, unsigned int soundHash, unsigned int busId,
    unsigned int sampleRate, unsigned int channels,
    unsigned int bufferSizeFrames, float volume, float pan,
    double startAtSeconds, bool looping, double loopingStartAt,
    float inputGainDb, int captureDeviceID,
    const std::string &mirrorFilePath, unsigned int mirrorFormat,
    unsigned int mirrorBitsPerSample, CapturePlaybackStartInfo *info)
{
    if (info == nullptr)
        return nullPointer;
    if (startAtSeconds < 0 || loopingStartAt < 0)
        return invalidParameter;
    CaptureStartInfo captureInfo;
    PlayerErrors result =
        start(filePath, sampleRate, channels, bufferSizeFrames, inputGainDb,
              captureDeviceID, mirrorFilePath, mirrorFormat,
              mirrorBitsPerSample, &captureInfo);
    if (result != noError)
        return result;
    unsigned int handle = 0;
    result = mPlayer.play(soundHash, handle, busId, volume, pan, true, looping,
                          loopingStartAt);
    if (result != noError)
    {
        cancel();
        return result;
    }
    if (startAtSeconds > 0)
    {
        result = mPlayer.seek(handle, static_cast<float>(startAtSeconds));
        if (result != noError)
        {
            mPlayer.stop(handle);
            cancel();
            return result;
        }
    }
    mPlayer.setPause(handle, false);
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
    return noError;
}

PlayerErrors CaptureSession::stop(CaptureStopInfo *info)
{
    if (!mRecording || !mDeviceInitialized || mFile == nullptr)
        return invalidParameter;
    if (info == nullptr)
        return nullPointer;

    const bool deviceStopFailed = ma_device_stop(&mDevice) != MA_SUCCESS;
    const uint64_t stopTime = nowHostTimeNanos();
    ma_device_uninit(&mDevice);
    mWriter.stop();
    const CaptureWriterStats writerStats = mWriter.stats();
    const uint64_t dataBytes =
        writerStats.frameCount * mChannels * sizeof(float);
    const unsigned int mirrorFormat = mMirror.format();
    const uint64_t mirrorFrames = mMirror.frameCount();
    bool mirrorSucceeded =
        mirrorFormat != captureMirrorNone && mMirror.active() &&
        !mMirror.failed() && mirrorFrames == writerStats.frameCount;
    if (mirrorFormat != captureMirrorNone)
        mirrorSucceeded =
            mMirror.finish(!mirrorSucceeded) && mirrorSucceeded;
    const bool wavFinalized = finalizeWav(mFile, dataBytes);
    const bool wavClosed = fclose(mFile) == 0;

    info->sampleRate = mSampleRate;
    info->channels = mChannels;
    info->frameCount = writerStats.frameCount;
    info->sessionStartHostTimeNanos = mSessionStartHostTimeNanos;
    info->captureStartHostTimeNanos = mStartHostTimeNanos;
    info->firstInputBufferHostTimeNanos =
        mFirstInputHostTimeNanos.load();
    info->firstInputBufferFrameIndex = mFirstInputFrameIndex.load();
    info->captureStopHostTimeNanos = stopTime;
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
    const std::string path = mFilePath;
    if (mDeviceInitialized)
    {
        ma_device_stop(&mDevice);
        ma_device_uninit(&mDevice);
    }
    mWriter.stop();
    if (mFile != nullptr)
        fclose(mFile);
    mMirror.finish(true);
    reset();
    if (!path.empty())
        remove(path.c_str());
    return noError;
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
    if (!mRecording || !mDeviceInitialized || mFile == nullptr)
        return captureControlNotRecording;
    if (mPaused.load())
        return captureControlAlreadyPaused;

    // From here on no input is kept. Wait out a callback that read the flag
    // before it was set; callbacks are short and never wait on this thread.
    const uint64_t pauseTime = nowHostTimeNanos();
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

    // Nothing enqueues now, so the queue can be written out and flushed. The
    // WAV header keeps its sizes until stop, as while recording.
    const bool flushed = mWriter.waitUntilWritten(2000);
    const CaptureWriterStats writerStats = mWriter.stats();

    mPauseHostTimeNanos = pauseTime;
    ++mPauseCount;

    info->pauseHostTimeNanos = pauseTime;
    info->takeFrameCount = mFrameCount.load();
    info->fileFrameCount = writerStats.frameCount;
    info->mirrorFrameCount = mMirror.frameCount();
    info->writerOverflowFrames = writerStats.overflowFrames;
    info->writerSilenceFrames = writerStats.silenceFrames;
    info->writerFailed = writerStats.failed;
    info->flushed = flushed;
    info->inputDeviceStopped = deviceStopped;
    return captureControlOk;
}

CaptureControlResult CaptureSession::resume(CaptureResumeInfo *info)
{
    if (!mPlayer.mInited)
        return captureControlBackendNotInitialized;
    if (info == nullptr)
        return captureControlNullPointer;
    if (!mRecording || !mDeviceInitialized || mFile == nullptr)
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
    return captureControlOk;
}

void CaptureSession::reset()
{
    mWriter.stop();
    mDeviceInitialized = false;
    mRecording = false;
    mFile = nullptr;
    mFilePath.clear();
    mSampleRate = 0;
    mChannels = 0;
    mSessionStartHostTimeNanos = 0;
    mStartHostTimeNanos = 0;
    mInputGain = 1.0f;
    mGainBuffer.clear();
    mFrameCount.store(0);
    publishLastInputBuffer(0, 0);
    mFirstInputHostTimeNanos.store(0);
    mFirstInputFrameIndex.store(0);
    mCurrentPeak.store(0.0f);
    mCurrentRms.store(0.0f);
    mPeakSinceLastRead.store(0.0f);
    mHeldPeak.store(0.0f);
    mPaused.store(false);
    mAwaitingResumeInput.store(false);
    mResumeFirstInputHostTimeNanos.store(0);
    mPauseHostTimeNanos = 0;
    mResumeHostTimeNanos = 0;
    mFinishedPausesNanos = 0;
    mPauseCount = 0;
    mMirror.reset();
}

std::vector<CaptureDevice> Player::listCaptureDevices()
{
    return CaptureSession::listDevices();
}

PlayerErrors Player::startCapture(
    const std::string &filePath, unsigned int sampleRate,
    unsigned int channels, unsigned int bufferSizeFrames, float inputGainDb,
    int captureDeviceID, const std::string &mirrorFilePath,
    unsigned int mirrorFormat, unsigned int mirrorBitsPerSample,
    CaptureStartInfo *info)
{
    return mCaptureSession->start(
        filePath, sampleRate, channels, bufferSizeFrames, inputGainDb,
        captureDeviceID, mirrorFilePath, mirrorFormat, mirrorBitsPerSample,
        info);
}

PlayerErrors Player::startCaptureAndPlay(
    const std::string &filePath, unsigned int soundHash, unsigned int busId,
    unsigned int sampleRate, unsigned int channels,
    unsigned int bufferSizeFrames, float volume, float pan,
    double startAtSeconds, bool looping, double loopingStartAt,
    float inputGainDb, int captureDeviceID,
    const std::string &mirrorFilePath, unsigned int mirrorFormat,
    unsigned int mirrorBitsPerSample, CapturePlaybackStartInfo *info)
{
    return mCaptureSession->startAndPlay(
        filePath, soundHash, busId, sampleRate, channels, bufferSizeFrames,
        volume, pan, startAtSeconds, looping, loopingStartAt, inputGainDb,
        captureDeviceID, mirrorFilePath, mirrorFormat, mirrorBitsPerSample,
        info);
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
