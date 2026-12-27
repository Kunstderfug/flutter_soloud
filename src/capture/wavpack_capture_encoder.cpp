#include "wavpack_capture_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#if !defined(NO_WAVPACK_LIBS)
#if defined(__APPLE__)
#define ChunkHeader WavpackChunkHeader
#endif
#include "wavpack/include/wavpack.h"
#if defined(__APPLE__)
#undef ChunkHeader
#endif

namespace
{
    struct WavPackCaptureEncoderState
    {
        // Discards a file nobody closed.
        StudioOutputFile file;
        WavpackContext *context = nullptr;
        unsigned int channels = 0;
        unsigned int bitsPerSample = 0;
        bool isFloat = false;
        bool failed = false;
        std::vector<int32_t> sampleBuffer;

        ~WavPackCaptureEncoderState()
        {
            if (context != nullptr)
                WavpackCloseFile(context);
        }
    };

    int32_t floatToWavPackPcm(float sample, unsigned int bitsPerSample)
    {
        if (!std::isfinite(sample))
            sample = 0.0f;
        const float clamped = std::clamp(sample, -1.0f, 1.0f);
        const int32_t maxValue =
            static_cast<int32_t>((uint32_t{1} << (bitsPerSample - 1)) - 1);
        const int32_t minValue =
            -static_cast<int32_t>(uint32_t{1} << (bitsPerSample - 1));
        const int64_t scaled =
            static_cast<int64_t>(std::lrintf(clamped * maxValue));
        return static_cast<int32_t>(
            std::clamp<int64_t>(scaled, minValue, maxValue));
    }

    int writeWavPackCaptureBlock(void *id, void *data, int32_t length)
    {
        auto *encoder = static_cast<WavPackCaptureEncoderState *>(id);
        if (encoder == nullptr || data == nullptr || length <= 0 ||
            encoder->failed)
            return 0;
        if (!encoder->file.write(data, static_cast<size_t>(length)))
        {
            encoder->failed = true;
            return 0;
        }
        return 1;
    }

    uint32_t wavPackCaptureChannelMask(unsigned int channels)
    {
        if (channels == 1)
            return 0x4;
        if (channels == 2)
            return 0x3;
        return channels >= 32 ? 0 : (uint32_t{1} << channels) - 1;
    }
}

StudioCodecResult prepareWavPackCaptureMirror(const std::string &filePath,
                                              unsigned int sampleRate,
                                              unsigned int channels,
                                              unsigned int bitsPerSample,
                                              StudioFileCreation creation,
                                              void **outEncoder)
{
    if (outEncoder == nullptr || filePath.empty() || sampleRate == 0 ||
        channels == 0 ||
        (bitsPerSample != 16 && bitsPerSample != 24 && bitsPerSample != 32))
        return studioCodecUnsupported;

    auto encoder = std::make_unique<WavPackCaptureEncoderState>();
    encoder->channels = channels;
    encoder->bitsPerSample = bitsPerSample;
    encoder->isFloat = bitsPerSample == 32;
    const StudioCodecResult opened = encoder->file.open(filePath, creation);
    if (opened != studioCodecOk)
        return opened;
    // From here on a failed return destroys [encoder], and the file with it.
    encoder->context = WavpackOpenFileOutput(writeWavPackCaptureBlock,
                                             encoder.get(), nullptr);
    if (encoder->context == nullptr)
        return studioCodecResourceLimit;

    WavpackConfig config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = static_cast<int32_t>(sampleRate);
    config.num_channels = static_cast<int>(channels);
    config.bits_per_sample = static_cast<int>(bitsPerSample);
    config.bytes_per_sample = static_cast<int>((bitsPerSample + 7) / 8);
    config.channel_mask =
        static_cast<int32_t>(wavPackCaptureChannelMask(channels));
    if (encoder->isFloat)
        config.float_norm_exp = 127;
    if (!WavpackSetConfiguration64(encoder->context, &config, -1, nullptr) ||
        !WavpackPackInit(encoder->context))
        return encoder->file.error() != studioCodecOk ? encoder->file.error()
                                                      : studioCodecUnsupported;
    *outEncoder = encoder.release();
    return studioCodecOk;
}

bool encodeWavPackCaptureMirror(void *opaque, const float *samples,
                                ma_uint32 frameCount)
{
    auto *encoder = static_cast<WavPackCaptureEncoderState *>(opaque);
    if (encoder == nullptr || encoder->context == nullptr ||
        samples == nullptr || frameCount == 0 || encoder->channels == 0)
        return false;
    const size_t sampleCount =
        static_cast<size_t>(frameCount) * encoder->channels;
    try
    {
        encoder->sampleBuffer.resize(sampleCount);
    }
    catch (...)
    {
        encoder->failed = true;
        return false;
    }
    for (size_t i = 0; i < sampleCount; ++i)
    {
        if (encoder->isFloat)
        {
            float sample = std::isfinite(samples[i]) ? samples[i] : 0.0f;
            sample = std::clamp(sample, -1.0f, 1.0f);
            memcpy(&encoder->sampleBuffer[i], &sample, sizeof(sample));
        }
        else
        {
            encoder->sampleBuffer[i] =
                floatToWavPackPcm(samples[i], encoder->bitsPerSample);
        }
    }
    if (!WavpackPackSamples(encoder->context, encoder->sampleBuffer.data(),
                            frameCount))
    {
        encoder->failed = true;
        return false;
    }
    return true;
}

bool encodeWavPackCaptureMirrorPcm24(void *opaque, const int32_t *samples,
                                     ma_uint32 frameCount)
{
    auto *encoder = static_cast<WavPackCaptureEncoderState *>(opaque);
    if (encoder == nullptr || encoder->context == nullptr ||
        samples == nullptr || frameCount == 0 ||
        encoder->bitsPerSample != 24)
        return false;
    // WavPack works in the buffer it is given, so hand it a copy.
    try
    {
        encoder->sampleBuffer.assign(
            samples,
            samples + static_cast<size_t>(frameCount) * encoder->channels);
    }
    catch (...)
    {
        encoder->failed = true;
        return false;
    }
    if (!WavpackPackSamples(encoder->context, encoder->sampleBuffer.data(),
                            frameCount))
    {
        encoder->failed = true;
        return false;
    }
    return true;
}

bool flushWavPackCaptureMirror(void *opaque)
{
    auto *encoder = static_cast<WavPackCaptureEncoderState *>(opaque);
    if (encoder == nullptr || encoder->failed)
        return false;
    if (!encoder->file.flush())
        encoder->failed = true;
    return !encoder->failed;
}

bool finishWavPackCaptureMirror(void *opaque)
{
    const std::unique_ptr<WavPackCaptureEncoderState> encoder(
        static_cast<WavPackCaptureEncoderState *>(opaque));
    if (encoder == nullptr)
        return false;
    bool succeeded = !encoder->failed;
    succeeded = WavpackFlushSamples(encoder->context) && succeeded;
    succeeded = succeeded && encoder->file.commit();
    if (!succeeded)
        encoder->file.discard();
    return succeeded;
}

void discardWavPackCaptureMirror(void *opaque)
{
    delete static_cast<WavPackCaptureEncoderState *>(opaque);
}
#else
StudioCodecResult prepareWavPackCaptureMirror(const std::string &, unsigned int,
                                              unsigned int, unsigned int,
                                              StudioFileCreation, void **)
{
    return studioCodecUnsupported;
}
bool encodeWavPackCaptureMirror(void *, const float *, ma_uint32)
{
    return false;
}
bool encodeWavPackCaptureMirrorPcm24(void *, const int32_t *, ma_uint32)
{
    return false;
}
bool flushWavPackCaptureMirror(void *)
{
    return false;
}
bool finishWavPackCaptureMirror(void *)
{
    return false;
}
void discardWavPackCaptureMirror(void *)
{
}
#endif
