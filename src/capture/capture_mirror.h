#pragma once

#include "capture_models.h"
#include "flac_file_encoder.h"
#include "opus_file_encoder.h"

#include <cstdint>
#include <string>
#include <vector>

// The compressed copy written next to the safety WAV. Not thread-safe: the
// session's thread calls prepare() before the writer thread starts and
// finish() after it ended; in between only the writer thread touches it.
class CaptureMirror
{
public:
    // Always true: a mirror that cannot be opened is failed(), and the
    // session records without it. Only a file this call created or opened is
    // ever deleted. With a strict format the file must not exist yet.
    bool prepare(const std::string &filePath, const CaptureFormat &format,
                 unsigned int sampleRate, unsigned int channels);
    // The 32-bit float input, for a mirror that does not take 24-bit samples.
    bool encode(const float *samples, ma_uint32 frameCount);
    bool encodePcm24(const int32_t *samples, ma_uint32 frameCount);
    // Pushes finished blocks and pages to disk; partial ones stay in the
    // encoder.
    bool flush();
    bool finish(bool deleteOutput);
    void reset();

    unsigned int format() const { return mFormat; }
    bool active() const { return mActive; }
    bool failed() const { return mFailed; }
    // Whether the writer calls encodePcm24() instead of encode().
    bool takesPcm24() const { return mTakesPcm24; }
    uint64_t frameCount() const { return mFrameCount; }

private:
    bool finishEncode(bool succeeded, ma_uint32 frameCount);

    std::string mFilePath;
    unsigned int mFormat = captureMirrorNone;
    unsigned int mBitsPerSample = 0;
    unsigned int mChannels = 0;
    bool mActive = false;
    // Whether the file at mFilePath is this mirror's to delete.
    bool mOwnsOutputFile = false;
    bool mFailed = false;
    bool mTakesPcm24 = false;
    FlacFileEncoder mFlac;
    OpusFileEncoder mOpus;
    void *mWavPack = nullptr;
    std::vector<int32_t> mIntBuffer;
    uint64_t mFrameCount = 0;
};
