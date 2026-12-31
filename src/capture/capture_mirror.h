#pragma once

#include "capture_models.h"
#include "flac_file_encoder.h"
#include "opus_file_encoder.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// Why a mirror could not be started. Only a storage failure is a reason for a
// V2 capture to go on with the WAV alone: the others mean the request or the
// app has a problem that the user has to hear about.
enum CaptureMirrorStatus
{
    captureMirrorOk,
    // The file cannot be created or written: no permission, no such folder, a
    // full disk.
    captureMirrorStorageFailed,
    // A strict format found something at the path already.
    captureMirrorFileExists,
    captureMirrorOutOfMemory,
    // The codec is missing from this build or refused the format.
    captureMirrorCodecFailed,
};

// The compressed copy written next to the safety WAV. Not thread-safe, apart
// from health(), active() and failed(): the session's thread calls prepare()
// before the writer thread starts and finish() after it ended; in between only
// the writer thread touches it.
class CaptureMirror
{
public:
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    static inline thread_local unsigned finishesForTesting = 0;
#endif
    // Anything but captureMirrorOk leaves a mirror that is failed(), which a
    // session may still record without, and no file of its own. With a strict
    // format the file must not exist yet.
    CaptureMirrorStatus prepare(const std::string &filePath,
                                const CaptureFormat &format,
                                unsigned int sampleRate,
                                unsigned int channels) noexcept;
    // The 32-bit float input, for a mirror that does not take 24-bit samples.
    bool encode(const float *samples, ma_uint32 frameCount);
    bool encodePcm24(const int32_t *samples, ma_uint32 frameCount);
    // Pushes finished blocks and pages to disk; partial ones stay in the
    // encoder.
    bool flush();
    // Ends the file; true when it is complete and kept. A failed or unwanted
    // one is deleted, but never another file that has taken its place since.
    bool finish(bool deleteOutput);
    void reset();
    // With health withdrawn and no active encoder, including fileless starts.
    void resetHealth() noexcept { mHealth.store(0, std::memory_order_release); }

    unsigned int format() const { return mFormat; }
    // Whether it is still encoding, and whether it broke, at one moment. Safe
    // on any thread while the writer thread uses the mirror; the rest of this
    // class is not.
    struct Health
    {
        bool active;
        bool failed;
    };
    Health health() const
    {
        const unsigned int bits = mHealth.load(std::memory_order_acquire);
        return {bits == activeBit, (bits & failedBit) != 0};
    }
    // Whether its file is open. After a failure that lasts until finish().
    bool active() const
    {
        return (mHealth.load(std::memory_order_acquire) & activeBit) != 0;
    }
    bool failed() const { return health().failed; }
    // Whether the writer calls encodePcm24() instead of encode().
    bool takesPcm24() const { return mTakesPcm24; }
    uint64_t frameCount() const { return mFrameCount; }

private:
    StudioCodecResult open(const std::string &filePath,
                           const CaptureFormat &format,
                           unsigned int sampleRate);
    bool closeKeeping();
    void discard();
    bool finishEncode(bool succeeded, ma_uint32 frameCount);

    unsigned int mFormat = captureMirrorNone;
    unsigned int mBitsPerSample = 0;
    unsigned int mChannels = 0;
    static constexpr unsigned int activeBit = 1;
    static constexpr unsigned int failedBit = 2;
    // Written by one thread at a time: the session's before the writer thread
    // starts and after it ends, the writer thread between.
    std::atomic<unsigned int> mHealth{0};
    bool mTakesPcm24 = false;
    FlacFileEncoder mFlac;
    OpusFileEncoder mOpus;
    void *mWavPack = nullptr;
    std::vector<int32_t> mIntBuffer;
    uint64_t mFrameCount = 0;
};
