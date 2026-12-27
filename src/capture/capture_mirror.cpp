#include "capture_mirror.h"
#include "studio_file.h"
#include "wavpack_capture_encoder.h"

#include <algorithm>
#include <cmath>

namespace
{
    // The first capture exports' FLAC scale, kept so they write the same
    // files. The V2 exports use quantizePcm24().
    int32_t floatToFlacPcm(float sample, unsigned int bitsPerSample)
    {
        if (!std::isfinite(sample))
            sample = 0.0f;
        const float clamped = std::clamp(sample, -1.0f, 1.0f);
        const int32_t maxValue =
            static_cast<int32_t>((uint32_t{1} << (bitsPerSample - 1)) - 1);
        const int32_t minValue =
            -static_cast<int32_t>(uint32_t{1} << (bitsPerSample - 1));
        return static_cast<int32_t>(std::clamp<int64_t>(
            static_cast<int64_t>(std::lrintf(clamped * maxValue)),
            minValue, maxValue));
    }

    unsigned int normalizeCaptureMirrorBits(unsigned int format,
                                            unsigned int bits)
    {
        if (format == captureMirrorWavPack)
            return bits == 16 || bits == 24 || bits == 32 ? bits : 24;
        if (format == captureMirrorFlac)
            return bits == 16 ? 16 : 24;
        return 0;
    }
}

bool CaptureMirror::prepare(const std::string &filePath,
                            const CaptureFormat &format,
                            unsigned int sampleRate, unsigned int channels)
{
    reset();
    if (format.mirrorFormat == captureMirrorNone)
        return true;
    mFilePath = filePath;
    mFormat = format.mirrorFormat;
    mBitsPerSample =
        normalizeCaptureMirrorBits(mFormat, format.mirrorBitsPerSample);
    mChannels = channels;
    // Opus came with the V2 exports; the first ones never had it.
    const bool opus = mFormat == captureMirrorOpus && format.strict;
    if (filePath.empty() || (mBitsPerSample == 0 && !opus))
    {
        mFailed = true;
        return true;
    }

    // The encoders clean up after an open that fails, so there is nothing to
    // delete here until one succeeds.
    const StudioFileCreation creation =
        format.strict ? studioFileNew : studioFileReplace;
    try
    {
        if (opus)
        {
            mTakesPcm24 = true;
            mActive = mOpus.open(filePath, channels, format.mirrorBitrate) ==
                      studioCodecOk;
        }
        else if (mFormat == captureMirrorFlac)
        {
            mTakesPcm24 = format.strict;
            mActive = mFlac.open(filePath, sampleRate, channels,
                                 mBitsPerSample, creation) == studioCodecOk;
        }
        else
        {
            mTakesPcm24 = format.wavBitsPerSample == 24;
            mActive = prepareWavPackCaptureMirror(
                filePath, sampleRate, channels, mBitsPerSample, creation,
                &mWavPack);
        }
    }
    catch (...)
    {
        mActive = false;
    }
    mOwnsOutputFile = mActive;
    mFailed = !mActive;
    return true;
}

bool CaptureMirror::encode(const float *samples, ma_uint32 frameCount)
{
    if (!mActive || samples == nullptr || frameCount == 0)
        return true;
    bool succeeded = false;
    // Runs on the writer thread, where an exception would end the app.
    try
    {
        if (mFormat == captureMirrorFlac)
        {
            const size_t sampleCount =
                static_cast<size_t>(frameCount) * mChannels;
            mIntBuffer.resize(sampleCount);
            for (size_t i = 0; i < sampleCount; ++i)
                mIntBuffer[i] = floatToFlacPcm(samples[i], mBitsPerSample);
            succeeded =
                mFlac.encode(mIntBuffer.data(), frameCount) == studioCodecOk;
        }
        else if (mFormat == captureMirrorWavPack)
        {
            succeeded =
                encodeWavPackCaptureMirror(mWavPack, samples, frameCount);
        }
    }
    catch (...)
    {
        succeeded = false;
    }
    return finishEncode(succeeded, frameCount);
}

bool CaptureMirror::encodePcm24(const int32_t *samples, ma_uint32 frameCount)
{
    if (!mActive || samples == nullptr || frameCount == 0)
        return true;
    bool succeeded = false;
    try
    {
        if (mFormat == captureMirrorFlac)
            succeeded = mFlac.encode(samples, frameCount) == studioCodecOk;
        else if (mFormat == captureMirrorOpus)
            succeeded = mOpus.encode(samples, frameCount) == studioCodecOk;
        else
            succeeded = encodeWavPackCaptureMirrorPcm24(mWavPack, samples,
                                                        frameCount);
    }
    catch (...)
    {
        succeeded = false;
    }
    return finishEncode(succeeded, frameCount);
}

bool CaptureMirror::finishEncode(bool succeeded, ma_uint32 frameCount)
{
    if (succeeded)
        mFrameCount += frameCount;
    else
        mFailed = true;
    return succeeded;
}

bool CaptureMirror::flush()
{
    if (!mActive)
        return true;
    bool succeeded = false;
    if (mFormat == captureMirrorFlac)
        succeeded = mFlac.flush() == studioCodecOk;
    else if (mFormat == captureMirrorOpus)
        succeeded = mOpus.flush() == studioCodecOk;
    else
        succeeded = flushWavPackCaptureMirror(mWavPack);
    if (!succeeded)
        mFailed = true;
    return succeeded;
}

bool CaptureMirror::finish(bool deleteOutput)
{
    bool succeeded = !mFailed;
    if (mActive)
    {
        bool closed = false;
        if (mFormat == captureMirrorFlac)
            closed = mFlac.finish() == studioCodecOk;
        else if (mFormat == captureMirrorOpus)
            closed = mOpus.finish() == studioCodecOk;
        else
            closed = finishWavPackCaptureMirror(mWavPack);
        succeeded = closed && succeeded;
    }
    mWavPack = nullptr;
    mActive = false;
    if (mOwnsOutputFile && (deleteOutput || !succeeded))
        removeStudioFile(mFilePath);
    mOwnsOutputFile = false;
    return succeeded && !deleteOutput;
}

void CaptureMirror::reset()
{
    if (mActive)
        finish(true);
    mFilePath.clear();
    mFormat = captureMirrorNone;
    mBitsPerSample = 0;
    mChannels = 0;
    mActive = false;
    mOwnsOutputFile = false;
    mFailed = false;
    mTakesPcm24 = false;
    mWavPack = nullptr;
    mIntBuffer.clear();
    mFrameCount = 0;
}
