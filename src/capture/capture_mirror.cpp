#include "capture_mirror.h"
#include "wavpack_capture_encoder.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <stdexcept>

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

    CaptureMirrorStatus mirrorStatus(StudioCodecResult result)
    {
        switch (result)
        {
        case studioCodecOk:
            return captureMirrorOk;
        case studioCodecInvalidArgument:
            return captureMirrorFileExists;
        case studioCodecIoError:
        case studioCodecDiskFull:
            return captureMirrorStorageFailed;
        case studioCodecResourceLimit:
            return captureMirrorOutOfMemory;
        default:
            return captureMirrorCodecFailed;
        }
    }
}

CaptureMirrorStatus CaptureMirror::prepare(const std::string &filePath,
                                           const CaptureFormat &format,
                                           unsigned int sampleRate,
                                           unsigned int channels) noexcept
{
    reset();
    if (format.mirrorFormat == captureMirrorNone)
        return captureMirrorOk;
    mFormat = format.mirrorFormat;
    mBitsPerSample =
        normalizeCaptureMirrorBits(mFormat, format.mirrorBitsPerSample);
    mChannels = channels;
    CaptureMirrorStatus status = captureMirrorCodecFailed;
    // The encoders clean up after an open that fails or throws, so there is
    // nothing to delete here.
    try
    {
        status = mirrorStatus(open(filePath, format, sampleRate));
    }
    catch (const std::bad_alloc &)
    {
        status = captureMirrorOutOfMemory;
    }
    catch (const std::length_error &)
    {
        status = captureMirrorOutOfMemory;
    }
    catch (...)
    {
    }
    mHealth.store(status == captureMirrorOk ? activeBit : failedBit,
                  std::memory_order_release);
    return status;
}

StudioCodecResult CaptureMirror::open(const std::string &filePath,
                                      const CaptureFormat &format,
                                      unsigned int sampleRate)
{
    // Opus came with the V2 exports; the first ones never had it.
    const bool opus = mFormat == captureMirrorOpus && format.strict;
    if (mBitsPerSample == 0 && !opus)
        return studioCodecUnsupported;
    if (filePath.empty())
        return studioCodecIoError;
    const StudioFileCreation creation =
        format.strict ? studioFileNew : studioFileReplace;
    if (opus)
    {
        mTakesPcm24 = true;
        return mOpus.open(filePath, mChannels, format.mirrorBitrate);
    }
    if (mFormat == captureMirrorFlac)
    {
        mTakesPcm24 = format.strict;
        return mFlac.open(filePath, sampleRate, mChannels, mBitsPerSample,
                          creation);
    }
    mTakesPcm24 = format.wavBitsPerSample == 24;
    return prepareWavPackCaptureMirror(filePath, sampleRate, mChannels,
                                       mBitsPerSample, creation, &mWavPack);
}

bool CaptureMirror::encode(const float *samples, ma_uint32 frameCount)
{
    if (!active() || samples == nullptr || frameCount == 0)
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
    if (!active() || samples == nullptr || frameCount == 0)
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
        mHealth.fetch_or(failedBit, std::memory_order_release);
    return succeeded;
}

bool CaptureMirror::flush()
{
    if (!active())
        return true;
    bool succeeded = false;
    if (mFormat == captureMirrorFlac)
        succeeded = mFlac.flush() == studioCodecOk;
    else if (mFormat == captureMirrorOpus)
        succeeded = mOpus.flush() == studioCodecOk;
    else
        succeeded = flushWavPackCaptureMirror(mWavPack);
    if (!succeeded)
        mHealth.fetch_or(failedBit, std::memory_order_release);
    return succeeded;
}

bool CaptureMirror::finish(bool deleteOutput)
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    ++finishesForTesting;
#endif
    bool kept = !deleteOutput && !failed();
    if (active())
    {
        if (kept)
            kept = closeKeeping();
        else
            discard();
    }
    mWavPack = nullptr;
    mHealth.fetch_and(~activeBit, std::memory_order_release);
    return kept;
}

bool CaptureMirror::closeKeeping()
{
    if (mFormat == captureMirrorFlac)
        return mFlac.finish() == studioCodecOk;
    if (mFormat == captureMirrorOpus)
        return mOpus.finish() == studioCodecOk;
    return finishWavPackCaptureMirror(mWavPack);
}

void CaptureMirror::discard()
{
    if (mFormat == captureMirrorFlac)
        mFlac.discard();
    else if (mFormat == captureMirrorOpus)
        mOpus.discard();
    else
        discardWavPackCaptureMirror(mWavPack);
}

void CaptureMirror::reset()
{
    finish(true);
    mFormat = captureMirrorNone;
    mBitsPerSample = 0;
    mChannels = 0;
    resetHealth();
    mTakesPcm24 = false;
    mIntBuffer.clear();
    mFrameCount = 0;
}
