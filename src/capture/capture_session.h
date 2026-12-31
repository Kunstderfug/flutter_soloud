#pragma once

#include "capture_models.h"
#include "capture_mirror.h"
#include "capture_writer.h"
#include "enums.h"
#include "studio_file.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

class Player;

class CaptureSession
{
public:
    explicit CaptureSession(Player &player);
    ~CaptureSession();

    // [withNativeChannels] also asks each device how many channels it has,
    // which takes longer; otherwise nativeChannels stays 0.
    static std::vector<CaptureDevice>
    listDevices(bool withNativeChannels = false, bool routed = false);
    PlayerErrors start(const std::string &filePath, unsigned int sampleRate,
                       unsigned int channels, unsigned int bufferSizeFrames,
                       float inputGainDb, int captureDeviceID,
                       const std::string &mirrorFilePath,
                       const CaptureFormat &format,
                       CaptureStartInfo *info);
    PlayerErrors startAndPlay(const std::string &filePath,
                              unsigned int soundHash, unsigned int busId,
                              unsigned int sampleRate, unsigned int channels,
                              unsigned int bufferSizeFrames, float volume,
                              float pan, double startAtSeconds, bool looping,
                              double loopingStartAt, float inputGainDb,
                              int captureDeviceID,
                              const std::string &mirrorFilePath,
                              const CaptureFormat &format,
                              CapturePlaybackStartInfo *info);
    PlayerErrors stop(CaptureStopInfo *info);
    PlayerErrors cancel();
    bool isRecording() const;
    PlayerErrors clockSnapshot(CaptureClockInfo *info) const;
    PlayerErrors levelSnapshot(CaptureLevelInfo *info);
    // Reads only atomics that the writer thread publishes, so it never waits
    // for the disk. Works while paused. Any thread may call it at any time,
    // also while another one starts, stops or cancels a take: it then answers
    // for one whole take, or invalidParameter when none is running or the take
    // ended during the call. The session itself must outlive the call.
    PlayerErrors healthSnapshot(CaptureHealthInfo *info) const;
    double inputLatencySeconds() const;
    CaptureControlResult pause(CapturePauseInfo *info);
    CaptureControlResult resume(CaptureResumeInfo *info);

private:
    static void dataCallback(ma_device *device, void *output,
                             const void *input, ma_uint32 frameCount);
    static uint64_t nowHostTimeNanos();
    static void atomicMaxFloat(std::atomic<float> &target, float value);
    void handleFrames(const void *input, ma_uint32 frameCount);
    void publishLastInputBuffer(uint64_t endFrame, uint64_t hostTimeNanos);
    void readLastInputBuffer(uint64_t *endFrame,
                             uint64_t *hostTimeNanos) const;
    PlayerErrors open(const std::string &filePath, unsigned int sampleRate,
                      unsigned int channels, unsigned int bufferSizeFrames,
                      float inputGainDb, int captureDeviceID,
                      const std::string &mirrorFilePath,
                      const CaptureFormat &format, CaptureStartInfo *info);
    // From here on healthSnapshot() no longer answers for this take.
    void withdrawHealth() noexcept;
    // Ends the capture at whatever point it reached: releases the device,
    // stops the writer, and closes and deletes the files it created.
    void abandon() noexcept;
    void reset();

    Player &mPlayer;
    ma_device mDevice{};
    bool mDeviceInitialized = false;
    bool mRecording = false;
    // Odd while a take runs and healthSnapshot() may answer for it, even
    // otherwise. Only grows, so no two takes share a number. Changed by the
    // thread that starts and stops takes, read by any.
    std::atomic<uint64_t> mHealthGeneration{0};
    FILE *mFile = nullptr;
    // Holds the take's file, to never delete another one in its place.
    StudioFilePin mWavPin;
    unsigned int mSampleRate = 0;
    unsigned int mChannels = 0;
    unsigned int mWavBitsPerSample = 32;
    uint64_t mSessionStartHostTimeNanos = 0;
    uint64_t mStartHostTimeNanos = 0;
    float mInputGain = 1.0f;
    bool mListenOnly = false;
    unsigned int mDeviceChannels = 0;
    unsigned int mFirstChannel = 0;
    size_t mChunkFrames = 0;
    std::vector<float> mWorkBuffer;
    CaptureMirror mMirror;
    CaptureWriter mWriter;
    std::atomic<uint64_t> mFrameCount{0};
    std::atomic<uint64_t> mFirstInputHostTimeNanos{0};
    std::atomic<uint64_t> mFirstInputFrameIndex{0};
    std::atomic<float> mCurrentPeak{0.0f};
    std::atomic<float> mCurrentRms{0.0f};
    std::atomic<float> mPeakSinceLastRead{0.0f};
    std::atomic<float> mHeldPeak{0.0f};

    // The latest kept input buffer: the take frame count right after it and
    // the host time it reached the callback. The callback is the only writer
    // and must not block, and the reader (the Dart thread) needs both values
    // from the same buffer, so they sit behind a sequence lock: the writer
    // makes mLastInputBufferSeq odd, stores both, then makes it even again;
    // the reader retries while it is odd or changed under it. A 16-byte
    // atomic would do the same job but is not lock-free on every target
    // (it can fall back to a library lock), which the callback must avoid.
    std::atomic<uint64_t> mLastInputBufferSeq{0};
    std::atomic<uint64_t> mLastInputBufferEndFrame{0};
    std::atomic<uint64_t> mLastInputBufferHostTimeNanos{0};

    // Pause and resume. While mPaused is set the input callback keeps
    // nothing. mCallbacksInFlight lets pause() wait out a callback that
    // started before the flag was set.
    std::atomic<bool> mPaused{false};
    std::atomic<int> mCallbacksInFlight{0};
    std::atomic<bool> mAwaitingResumeInput{false};
    std::atomic<uint64_t> mResumeFirstInputHostTimeNanos{0};
    uint64_t mPauseHostTimeNanos = 0;
    uint64_t mResumeHostTimeNanos = 0;
    uint64_t mFinishedPausesNanos = 0;
    unsigned int mPauseCount = 0;
};
