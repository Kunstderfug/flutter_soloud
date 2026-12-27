#include "flac_file_encoder.h"

#if !defined(NO_XIPH_LIBS)
#include <FLAC/format.h>
#include <FLAC/stream_encoder.h>

struct FlacFileEncoder::State
{
    StudioOutputFile file;
    FLAC__StreamEncoder *encoder = nullptr;

    ~State()
    {
        // Deleting an open encoder finishes it through the callbacks, so this
        // runs before the file goes.
        if (encoder != nullptr)
            FLAC__stream_encoder_delete(encoder);
    }

    StudioCodecResult failure() const
    {
        if (file.error() != studioCodecOk)
            return file.error();
        return FLAC__stream_encoder_get_state(encoder) ==
                       FLAC__STREAM_ENCODER_MEMORY_ALLOCATION_ERROR
                   ? studioCodecResourceLimit
                   : studioCodecDamagedAudio;
    }

    static FLAC__StreamEncoderWriteStatus write(
        const FLAC__StreamEncoder *, const FLAC__byte buffer[], size_t bytes,
        uint32_t, uint32_t, void *client)
    {
        return static_cast<State *>(client)->file.write(buffer, bytes)
                   ? FLAC__STREAM_ENCODER_WRITE_STATUS_OK
                   : FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    }

    static FLAC__StreamEncoderSeekStatus seek(const FLAC__StreamEncoder *,
                                              FLAC__uint64 offset,
                                              void *client)
    {
        return static_cast<State *>(client)->file.seek(offset)
                   ? FLAC__STREAM_ENCODER_SEEK_STATUS_OK
                   : FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
    }

    static FLAC__StreamEncoderTellStatus tell(const FLAC__StreamEncoder *,
                                              FLAC__uint64 *offset,
                                              void *client)
    {
        uint64_t position = 0;
        if (!static_cast<State *>(client)->file.tell(&position))
            return FLAC__STREAM_ENCODER_TELL_STATUS_ERROR;
        *offset = position;
        return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
    }
};

bool FlacFileEncoder::supportsSampleRate(unsigned int sampleRate)
{
    return sampleRate > 0 && FLAC__format_sample_rate_is_subset(sampleRate);
}

StudioCodecResult FlacFileEncoder::open(const std::string &path,
                                        unsigned int sampleRate,
                                        unsigned int channels,
                                        unsigned int bitsPerSample,
                                        StudioFileCreation creation)
{
    if (mState != nullptr)
        return studioCodecInvalidArgument;
    if (!supportsSampleRate(sampleRate))
        return studioCodecUnsupported;
    auto state = std::make_unique<State>();
    state->encoder = FLAC__stream_encoder_new();
    if (state->encoder == nullptr)
        return studioCodecResourceLimit;
    if (!FLAC__stream_encoder_set_channels(state->encoder, channels) ||
        !FLAC__stream_encoder_set_sample_rate(state->encoder, sampleRate) ||
        !FLAC__stream_encoder_set_bits_per_sample(state->encoder,
                                                  bitsPerSample) ||
        !FLAC__stream_encoder_set_compression_level(state->encoder, 3))
        return studioCodecUnsupported;
    const StudioCodecResult opened = state->file.open(path, creation);
    if (opened != studioCodecOk)
        return opened;
    const auto status = FLAC__stream_encoder_init_stream(
        state->encoder, State::write, State::seek, State::tell, nullptr,
        state.get());
    if (status != FLAC__STREAM_ENCODER_INIT_STATUS_OK)
    {
        // [state] deletes the file it created.
        return status == FLAC__STREAM_ENCODER_INIT_STATUS_ENCODER_ERROR
                   ? state->failure()
                   : studioCodecUnsupported;
    }
    mState = std::move(state);
    return studioCodecOk;
}

StudioCodecResult FlacFileEncoder::encode(const int32_t *samples,
                                          uint32_t frameCount)
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    return FLAC__stream_encoder_process_interleaved(mState->encoder, samples,
                                                    frameCount)
               ? studioCodecOk
               : mState->failure();
}

StudioCodecResult FlacFileEncoder::flush()
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    return mState->file.flush() ? studioCodecOk : mState->file.error();
}

StudioCodecResult FlacFileEncoder::finish()
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    StudioCodecResult result = studioCodecOk;
    if (!FLAC__stream_encoder_finish(mState->encoder))
        result = mState->failure();
    if (result == studioCodecOk && !mState->file.commit())
        result = mState->file.error();
    if (result != studioCodecOk)
        mState->file.discard();
    mState.reset();
    return result;
}

#else

struct FlacFileEncoder::State
{
};

// libFLAC's own rule.
bool FlacFileEncoder::supportsSampleRate(unsigned int sampleRate)
{
    return sampleRate > 0 && sampleRate <= 655350 &&
           (sampleRate <= 65535 || sampleRate % 10 == 0);
}

StudioCodecResult FlacFileEncoder::open(const std::string &, unsigned int,
                                        unsigned int, unsigned int,
                                        StudioFileCreation)
{
    return studioCodecUnsupported;
}

StudioCodecResult FlacFileEncoder::encode(const int32_t *, uint32_t)
{
    return studioCodecUnsupported;
}

StudioCodecResult FlacFileEncoder::flush()
{
    return studioCodecUnsupported;
}

StudioCodecResult FlacFileEncoder::finish()
{
    return studioCodecUnsupported;
}

#endif

FlacFileEncoder::FlacFileEncoder() = default;
FlacFileEncoder::~FlacFileEncoder() = default;

void FlacFileEncoder::discard() noexcept
{
    mState.reset();
}
