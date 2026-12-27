#pragma once

#include "capture_models.h"
#include "flac_file_encoder.h"
#include "opus_file_encoder.h"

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

// The compressed copy written next to the safety WAV. Not thread-safe: the
// session's thread calls prepare() before the writer thread starts and
// finish() after it ended; in between only the writer thread touches it.
class CaptureMirror
{
public:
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

    unsigned int format() const { return mFormat; }
    bool active() const { return mActive; }
    bool failed() const { return mFailed; }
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
    bool mActive = false;
    bool mFailed = false;
    bool mTakesPcm24 = false;
    FlacFileEncoder mFlac;
    OpusFileEncoder mOpus;
    void *mWavPack = nullptr;
    std::vector<int32_t> mIntBuffer;
    uint64_t mFrameCount = 0;
};
