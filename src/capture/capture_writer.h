#pragma once

#include "capture_mirror.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

struct CaptureWriterStats
{
    uint64_t frameCount = 0;
    uint64_t overflowFrames = 0;
    uint64_t silenceFrames = 0;
    bool failed = false;
};

// What the writer thread had on disk when it answered a pause.
struct CaptureFlushResult
{
    // Every queued frame reached the WAV file and was flushed.
    bool flushed = false;
    uint64_t fileFrameCount = 0;
    uint64_t mirrorFrameCount = 0;
};

// Owns the disk side of a capture session. From start() until stop() returns,
// the WAV file and the mirror belong to the writer thread: no other thread
// writes, flushes or reads their state.
class CaptureWriter
{
public:
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    static inline thread_local unsigned stopsForTesting = 0;
#endif
    ~CaptureWriter();

    // [bitsPerSample] is the WAV's: 24 (PCM) or 32 (float).
    bool start(FILE *file, unsigned int sampleRate, unsigned int channels,
               unsigned int bufferSizeFrames, CaptureMirror *mirror,
               unsigned int bitsPerSample = 32, uint64_t capacityFramesOverride = 0);
    void releaseBuffers();
    uint64_t requestPauseFlush();
    CaptureFlushResult collectPauseFlush(uint64_t generation,
        std::chrono::steady_clock::time_point deadline);
    void stop();
    bool enqueue(const float *samples, ma_uint32 frameCount);
    CaptureWriterStats stats() const;
    // Only with the writer stopped and health withdrawn.
    void resetStats() noexcept;
    // Pause only: asks the writer thread to write every queued frame and any
    // overflow silence, flush the WAV and the mirror, and report the counts
    // at that moment. Call only once nothing is enqueueing any more. When the
    // answer does not come in time, flushed is false and the counts are the
    // latest known ones; the late answer never counts for a later pause.
    CaptureFlushResult flushForPause(unsigned int timeoutMs);

#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    bool startForTesting(FILE *file, unsigned int channels,
                         uint64_t capacityFrames, CaptureMirror *mirror,
                         unsigned int bitsPerSample = 32,
                         bool startThread = false);
    void drainForTesting();
    size_t ringSamplesForTesting() const { return mRing.capacity(); }
    void (*beforeSilenceForTesting)() = nullptr;
    void setFlushIntervalForTesting(std::chrono::milliseconds interval)
    {
        mFlushInterval = interval;
    }
    uint64_t timedFlushesForTesting() const { return mTimedFlushes.load(); }
    // Runs on the writer thread right before it answers a pause.
    void (*beforePauseAnswerForTesting)(uint64_t generation) = nullptr;
#endif

private:
    bool initialize(FILE *file, unsigned int channels,
                    uint64_t capacityFrames, unsigned int silenceChunkFrames,
                    CaptureMirror *mirror, unsigned int bitsPerSample,
                    bool startThread);
    void writerLoop();
    bool drainAvailable();
    bool drainSilence();
    bool writeFrames(const float *samples, ma_uint32 frameCount);
    bool writeChunk(const float *samples, ma_uint32 frameCount);
    void flushIfDue();
    void flushFiles();
    void answerPause(uint64_t generation);
    void failMirror();

    FILE *mFile = nullptr;
    unsigned int mChannels = 0;
    unsigned int mBitsPerSample = 32;
    CaptureMirror *mMirror = nullptr;
    std::thread mThread;
    std::mutex mConditionMutex;
    std::condition_variable mCondition;
    std::vector<float> mRing;
    std::vector<float> mSilence;
    // Writer thread scratch for one chunk, sized before it starts.
    std::vector<int32_t> mPcm24;
    std::vector<uint8_t> mPcm24Bytes;
    uint64_t mCapacitySamples = 0;
    std::atomic<uint64_t> mReadSample{0};
    std::atomic<uint64_t> mWriteSample{0};
    std::atomic<bool> mStopRequested{false};
    std::atomic<bool> mFailed{false};
    std::atomic<uint64_t> mWrittenFrames{0};
    std::atomic<uint64_t> mOverflowFrames{0};
    std::atomic<uint64_t> mSilenceFrames{0};
    // The mirror's frame count, published by the writer thread; 0 once the
    // mirror failed.
    std::atomic<uint64_t> mMirrorFrames{0};

    // Files are handed to the system (fflush) about once a second while the
    // disk keeps up, so a crash of the app loses about that much. They are not
    // forced onto the disk (no fsync), so a power cut, or a disk that stops
    // answering, can lose more. Writer thread only.
    std::chrono::milliseconds mFlushInterval{1000};
    std::chrono::steady_clock::time_point mLastFlush;
    bool mUnflushedFrames = false;
    std::atomic<uint64_t> mTimedFlushes{0};

    // Pause barrier. Each request has its own number and only the answer to
    // that number ends the wait. Numbers are never reused, not even by the
    // next session.
    std::atomic<uint64_t> mPauseRequested{0};
    uint64_t mPauseHandled = 0; // Writer thread only.
    std::mutex mPauseMutex;
    std::condition_variable mPauseCondition;
    uint64_t mPauseAnswered = 0;
    CaptureFlushResult mPauseAnswer;

    // Protects the overflow epoch. Once an overflow happens, later buffers are
    // dropped until the writer has emitted equivalent silence. This preserves
    // capture chronology without blocking the realtime callback on disk I/O.
    std::atomic<uint64_t> mOverflowEnqueuedFrames{0};
    std::atomic<uint64_t> mOverflowDrainedFrames{0};
};
