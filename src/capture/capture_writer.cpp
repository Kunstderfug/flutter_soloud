#include "capture_writer.h"

#include "pcm24.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace
{
    // Long runs are written in pieces, so the timed flush keeps its pace and
    // the scratch buffers stay small.
    constexpr ma_uint32 writeChunkFrames = 4096;
}

CaptureWriter::~CaptureWriter()
{
    stop();
}

bool CaptureWriter::start(FILE *file, unsigned int sampleRate,
                          unsigned int channels,
                          unsigned int bufferSizeFrames,
                          CaptureMirror *mirror,
                          unsigned int bitsPerSample, uint64_t capacityFramesOverride)
{
    const uint64_t capacityFrames = capacityFramesOverride
        ? capacityFramesOverride
        : std::max<uint64_t>(static_cast<uint64_t>(bufferSizeFrames) * 64,
                             static_cast<uint64_t>(sampleRate) * 2);
    return initialize(file, channels, capacityFrames,
                      std::max(bufferSizeFrames, 4096u), mirror,
                      bitsPerSample, true);
}

bool CaptureWriter::initialize(FILE *file, unsigned int channels,
                               uint64_t capacityFrames,
                               unsigned int silenceChunkFrames,
                               CaptureMirror *mirror,
                               unsigned int bitsPerSample, bool startThread)
{
    stop();
    if (file == nullptr || channels == 0 || channels > 2 || capacityFrames == 0 ||
        capacityFrames > mRing.max_size() / channels ||
        silenceChunkFrames > mSilence.max_size() / channels ||
        (bitsPerSample != 24 && bitsPerSample != 32))
        return false;
    mFile = file;
    mChannels = channels;
    mBitsPerSample = bitsPerSample;
    mMirror = mirror;
    mCapacitySamples = capacityFrames * channels;
    try
    {
        mRing.assign(static_cast<size_t>(mCapacitySamples), 0.0f);
        mSilence.assign(
            static_cast<size_t>(silenceChunkFrames) * channels, 0.0f);
        mPcm24.assign(static_cast<size_t>(writeChunkFrames) * channels, 0);
        mPcm24Bytes.assign(mPcm24.size() * 3, 0);
        mReadSample.store(0);
        mWriteSample.store(0);
        mStopRequested.store(false);
        resetStats();
        mLastFlush = std::chrono::steady_clock::now();
        mUnflushedFrames = false;
        mPauseHandled = mPauseRequested.load();
        mOverflowEnqueuedFrames.store(0);
        mOverflowDrainedFrames.store(0);
        if (startThread)
            mThread = std::thread(&CaptureWriter::writerLoop, this);
    }
    catch (...)
    {
        mRing.clear();
        mSilence.clear();
        mCapacitySamples = 0;
        return false;
    }
    return true;
}

void CaptureWriter::stop()
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    ++stopsForTesting;
#endif
    mStopRequested.store(true);
    mCondition.notify_one();
    if (mThread.joinable())
        mThread.join();
}

bool CaptureWriter::enqueue(const float *samples, ma_uint32 frameCount)
{
    if (samples == nullptr || frameCount == 0 || mChannels == 0 ||
        mCapacitySamples == 0 || mRing.empty())
        return false;

    const uint64_t sampleCount =
        static_cast<uint64_t>(frameCount) * mChannels;
    const auto enq = mOverflowEnqueuedFrames.load(std::memory_order_relaxed);
    const auto drop = [&] {
        mOverflowEnqueuedFrames.store(enq + frameCount, std::memory_order_release);
        mOverflowFrames.fetch_add(frameCount, std::memory_order_relaxed);
        mCondition.notify_one();
        return false;
    };
    if (enq != mOverflowDrainedFrames.load(std::memory_order_acquire))
        return drop();

    const uint64_t read = mReadSample.load(std::memory_order_acquire);
    const uint64_t write = mWriteSample.load(std::memory_order_relaxed);
    const uint64_t used = write - read;
    const uint64_t freeSamples =
        used >= mCapacitySamples ? 0 : mCapacitySamples - used;
    if (sampleCount > freeSamples)
        return drop();

    const uint64_t index = write % mCapacitySamples;
    const uint64_t first =
        std::min(sampleCount, mCapacitySamples - index);
    memcpy(&mRing[static_cast<size_t>(index)], samples,
           static_cast<size_t>(first) * sizeof(float));
    if (sampleCount > first)
        memcpy(mRing.data(), samples + first,
               static_cast<size_t>(sampleCount - first) * sizeof(float));
    mWriteSample.store(write + sampleCount, std::memory_order_release);
    mCondition.notify_one();
    return true;
}

bool CaptureWriter::drainAvailable()
{
    const uint64_t read = mReadSample.load(std::memory_order_relaxed);
    const uint64_t write = mWriteSample.load(std::memory_order_acquire);
    uint64_t samples = write - read;
    if (samples == 0 || mChannels == 0 || mCapacitySamples == 0)
        return false;
    const uint64_t index = read % mCapacitySamples;
    samples = std::min(samples, mCapacitySamples - index);
    samples -= samples % mChannels;
    if (samples == 0)
    {
        mReadSample.store(write, std::memory_order_release);
        return true;
    }
    writeFrames(&mRing[static_cast<size_t>(index)],
                static_cast<ma_uint32>(samples / mChannels));
    mReadSample.store(read + samples, std::memory_order_release);
    return true;
}

bool CaptureWriter::drainSilence()
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    if (beforeSilenceForTesting)
        beforeSilenceForTesting();
#endif
    const auto target = mOverflowEnqueuedFrames.load(std::memory_order_acquire);
    const auto drained = mOverflowDrainedFrames.load(std::memory_order_relaxed);
    if (drained == target)
        return false;
    // Acquiring the overflow also publishes earlier ring appends. The first
    // empty observation may have preceded both of those producer writes.
    if (drainAvailable())
        return true;
    const uint64_t pending = target - drained;
    const ma_uint32 chunkCapacity = static_cast<ma_uint32>(
        std::max<uint64_t>(1, mSilence.size() / mChannels));
    uint64_t written = 0;
    while (written < pending)
    {
        const auto chunk = static_cast<ma_uint32>(
            std::min<uint64_t>(pending - written, chunkCapacity));
        if (!writeFrames(mSilence.data(), chunk))
            break;
        mSilenceFrames.fetch_add(chunk);
        written += chunk;
    }

    mOverflowDrainedFrames.store(mFailed.load() ? target : drained + written,
                                 std::memory_order_release);
    return true;
}

void CaptureWriter::writerLoop()
{
    while (true)
    {
        // Read before the queue is checked: a pause is requested after the
        // last frame was queued, so a request seen here means the checks
        // below see that frame too.
        const uint64_t pauseRequest =
            mPauseRequested.load(std::memory_order_acquire);
        const bool stopRequested =
            mStopRequested.load(std::memory_order_acquire);
        if (drainAvailable() || drainSilence())
            continue;
        if (pauseRequest != mPauseHandled)
        {
            answerPause(pauseRequest);
            continue;
        }
        flushIfDue();
        if (stopRequested)
            break;
        std::unique_lock<std::mutex> lock(mConditionMutex);
        mCondition.wait_for(lock, std::chrono::milliseconds(5));
    }
}

bool CaptureWriter::writeFrames(const float *samples, ma_uint32 frameCount)
{
    while (frameCount > 0)
    {
        const ma_uint32 chunk = std::min(frameCount, writeChunkFrames);
        if (!writeChunk(samples, chunk))
            return false;
        samples += static_cast<size_t>(chunk) * mChannels;
        frameCount -= chunk;
        flushIfDue();
    }
    return !mFailed.load();
}

bool CaptureWriter::writeChunk(const float *samples, ma_uint32 frameCount)
{
    // After a failed write the end of the file is unknown, so nothing more is
    // written and what is there stays readable.
    if (mFile == nullptr || mFailed.load())
    {
        mFailed.store(true);
        return false;
    }
    const size_t sampleCount = static_cast<size_t>(frameCount) * mChannels;
    const bool mirrorActive = mMirror != nullptr && mMirror->active();
    const bool mirrorPcm24 = mirrorActive && mMirror->takesPcm24();
    if (mBitsPerSample == 24 || mirrorPcm24)
    {
        for (size_t i = 0; i < sampleCount; ++i)
            mPcm24[i] = quantizePcm24(samples[i]);
    }

    const void *data = samples;
    size_t bytes = sampleCount * sizeof(float);
    if (mBitsPerSample == 24)
    {
        for (size_t i = 0; i < sampleCount; ++i)
            packPcm24(mPcm24[i], &mPcm24Bytes[i * 3]);
        data = mPcm24Bytes.data();
        bytes = sampleCount * 3;
    }
    if (fwrite(data, 1, bytes, mFile) != bytes)
    {
        mFailed.store(true);
        return false;
    }
    mWrittenFrames.fetch_add(frameCount);
    mUnflushedFrames = true;

    if (mirrorActive)
    {
        const bool encoded =
            mirrorPcm24 ? mMirror->encodePcm24(mPcm24.data(), frameCount)
                        : mMirror->encode(samples, frameCount);
        if (encoded)
            mMirrorFrames.store(mMirror->frameCount());
        else
            failMirror();
    }
    return true;
}

// The recording goes on without its mirror.
void CaptureWriter::failMirror()
{
    mMirror->finish(true);
    mMirrorFrames.store(0);
}

void CaptureWriter::flushIfDue()
{
    if (!mUnflushedFrames ||
        std::chrono::steady_clock::now() - mLastFlush < mFlushInterval)
        return;
    flushFiles();
    mTimedFlushes.fetch_add(1);
}

void CaptureWriter::flushFiles()
{
    if (mFile == nullptr || fflush(mFile) != 0)
        mFailed.store(true);
    if (mMirror != nullptr && mMirror->active() && !mMirror->flush())
        failMirror();
    mUnflushedFrames = false;
    mLastFlush = std::chrono::steady_clock::now();
}

void CaptureWriter::answerPause(uint64_t generation)
{
    flushFiles();
    CaptureFlushResult answer;
    answer.flushed = !mFailed.load();
    answer.fileFrameCount = mWrittenFrames.load();
    answer.mirrorFrameCount = mMirrorFrames.load();
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    if (beforePauseAnswerForTesting != nullptr)
        beforePauseAnswerForTesting(generation);
#endif
    mPauseHandled = generation;
    {
        std::lock_guard<std::mutex> lock(mPauseMutex);
        mPauseAnswered = generation;
        mPauseAnswer = answer;
    }
    mPauseCondition.notify_all();
}

CaptureFlushResult CaptureWriter::flushForPause(unsigned int timeoutMs)
{
    return collectPauseFlush(requestPauseFlush(), std::chrono::steady_clock::now() +
                             std::chrono::milliseconds(timeoutMs));
}

void CaptureWriter::releaseBuffers()
{
    std::vector<float>().swap(mRing);
    std::vector<float>().swap(mSilence);
    std::vector<int32_t>().swap(mPcm24);
    std::vector<uint8_t>().swap(mPcm24Bytes);
    mCapacitySamples = 0;
}

uint64_t CaptureWriter::requestPauseFlush()
{
    if (!mThread.joinable())
        return 0;
    const auto generation = mPauseRequested.fetch_add(1, std::memory_order_acq_rel) + 1;
    mCondition.notify_one();
    return generation;
}

CaptureFlushResult CaptureWriter::collectPauseFlush(
    uint64_t generation, std::chrono::steady_clock::time_point deadline)
{
    CaptureFlushResult result;
    if (generation)
    {
        std::unique_lock<std::mutex> lock(mPauseMutex);
        if (mPauseCondition.wait_until(
                lock, deadline,
                [&] { return mPauseAnswered == generation; }))
            return mPauseAnswer;
    }
    result.fileFrameCount = mWrittenFrames.load();
    result.mirrorFrameCount = mMirrorFrames.load();
    return result;
}

CaptureWriterStats CaptureWriter::stats() const
{
    return {
        mWrittenFrames.load(),
        mOverflowFrames.load(),
        mSilenceFrames.load(),
        mFailed.load(),
    };
}

#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
bool CaptureWriter::startForTesting(FILE *file, unsigned int channels,
                                    uint64_t capacityFrames,
                                    CaptureMirror *mirror,
                                    unsigned int bitsPerSample,
                                    bool startThread)
{
    return initialize(file, channels, capacityFrames, 16, mirror,
                      bitsPerSample, startThread);
}

void CaptureWriter::drainForTesting()
{
    while (drainAvailable() || drainSilence())
    {
    }
}
#endif

void CaptureWriter::resetStats() noexcept
{
    mFailed.store(false);
    mWrittenFrames.store(0);
    mOverflowFrames.store(0);
    mSilenceFrames.store(0);
    mMirrorFrames.store(0);
    mTimedFlushes.store(0);
}
