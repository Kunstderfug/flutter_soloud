#include "opus_file_encoder.h"

#include "pcm24.h"

bool OpusFileEncoder::supportsBitrate(unsigned int bitrate)
{
    return bitrate >= 6000 && bitrate <= 510000;
}

#if !defined(NO_XIPH_LIBS)
#include <algorithm>
#include <cstring>
#include <ogg/ogg.h>
#include <random>
#include <vector>
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

namespace
{
    constexpr uint32_t packetFrames = 960; // 20 ms
    constexpr size_t maxPacketBytes = 1275 * 3 + 7;

    void putU16le(unsigned char *bytes, uint32_t value)
    {
        bytes[0] = static_cast<unsigned char>(value & 0xff);
        bytes[1] = static_cast<unsigned char>((value >> 8) & 0xff);
    }

    void putU32le(unsigned char *bytes, uint32_t value)
    {
        putU16le(bytes, value & 0xffff);
        putU16le(bytes + 2, value >> 16);
    }
}

struct OpusFileEncoder::State
{
    StudioOutputFile file;
    OpusEncoder *encoder = nullptr;
    ogg_stream_state stream{};
    bool streamReady = false;
    unsigned int channels = 0;
    uint32_t preSkip = 0;
    uint64_t capturedFrames = 0;
    // Frames handed to the encoder, padding included: the granule position of
    // the latest packet.
    int64_t encodedFrames = 0;
    ogg_int64_t packetNumber = 0;
    std::vector<float> pending;
    uint32_t pendingFrames = 0;
    std::vector<unsigned char> packetBytes;

    ~State()
    {
        if (streamReady)
            ogg_stream_clear(&stream);
        if (encoder != nullptr)
            opus_encoder_destroy(encoder);
    }

    StudioCodecResult writePages(bool flushAll)
    {
        ogg_page page;
        while ((flushAll ? ogg_stream_flush(&stream, &page)
                         : ogg_stream_pageout(&stream, &page)) != 0)
        {
            if (!file.write(page.header, static_cast<size_t>(page.header_len)) ||
                !file.write(page.body, static_cast<size_t>(page.body_len)))
                return file.error();
        }
        return ogg_stream_check(&stream) == 0 ? studioCodecOk
                                              : studioCodecResourceLimit;
    }

    StudioCodecResult addPacket(unsigned char *data, long size,
                                ogg_int64_t granule, bool first, bool last)
    {
        ogg_packet packet;
        packet.packet = data;
        packet.bytes = size;
        packet.b_o_s = first ? 1 : 0;
        packet.e_o_s = last ? 1 : 0;
        packet.granulepos = granule;
        packet.packetno = packetNumber++;
        return ogg_stream_packetin(&stream, &packet) == 0
                   ? studioCodecOk
                   : studioCodecResourceLimit;
    }

    StudioCodecResult writeHeaders()
    {
        unsigned char head[19];
        memcpy(head, "OpusHead", 8);
        head[8] = 1;
        head[9] = static_cast<unsigned char>(channels);
        putU16le(head + 10, preSkip);
        putU32le(head + 12, studioOpusSampleRate);
        putU16le(head + 16, 0);
        head[18] = 0;
        StudioCodecResult result =
            addPacket(head, sizeof(head), 0, true, false);
        if (result == studioCodecOk)
            result = writePages(true);
        if (result != studioCodecOk)
            return result;

        const char vendor[] = "flutter_soloud";
        constexpr size_t vendorBytes = sizeof(vendor) - 1;
        unsigned char tags[8 + 4 + vendorBytes + 4];
        memcpy(tags, "OpusTags", 8);
        putU32le(tags + 8, static_cast<uint32_t>(vendorBytes));
        memcpy(tags + 12, vendor, vendorBytes);
        putU32le(tags + 12 + vendorBytes, 0);
        result = addPacket(tags, sizeof(tags), 0, false, false);
        // Audio starts on its own page, as RFC 7845 requires.
        return result == studioCodecOk ? writePages(true) : result;
    }

    // Encodes the full packet in [pending]. [endGranule] is set for the last.
    StudioCodecResult encodePending(const int64_t *endGranule)
    {
        const opus_int32 bytes = opus_encode_float(
            encoder, pending.data(), static_cast<int>(packetFrames),
            packetBytes.data(), static_cast<opus_int32>(packetBytes.size()));
        if (bytes < 0)
            return bytes == OPUS_ALLOC_FAIL ? studioCodecResourceLimit
                                            : studioCodecDamagedAudio;
        pendingFrames = 0;
        encodedFrames += packetFrames;
        const StudioCodecResult result = addPacket(
            packetBytes.data(), bytes,
            endGranule != nullptr ? *endGranule : encodedFrames, false,
            endGranule != nullptr);
        return result == studioCodecOk ? writePages(endGranule != nullptr)
                                       : result;
    }
};

StudioCodecResult OpusFileEncoder::open(const std::string &path,
                                        unsigned int channels,
                                        unsigned int bitrate,
                                        StudioFileCreation creation)
{
    if (mState != nullptr)
        return studioCodecInvalidArgument;
    if (channels < 1 || channels > 2 || !supportsBitrate(bitrate))
        return studioCodecUnsupported;
    auto state = std::make_unique<State>();
    state->channels = channels;
    state->pending.resize(static_cast<size_t>(packetFrames) * channels);
    state->packetBytes.resize(maxPacketBytes);

    int error = OPUS_OK;
    state->encoder =
        opus_encoder_create(static_cast<opus_int32>(studioOpusSampleRate),
                            static_cast<int>(channels),
                            OPUS_APPLICATION_AUDIO, &error);
    if (state->encoder == nullptr || error != OPUS_OK)
        return studioCodecResourceLimit;
    opus_int32 lookahead = 0;
    if (opus_encoder_ctl(state->encoder,
                         OPUS_SET_BITRATE(static_cast<opus_int32>(bitrate))) !=
            OPUS_OK ||
        opus_encoder_ctl(state->encoder, OPUS_GET_LOOKAHEAD(&lookahead)) !=
            OPUS_OK ||
        lookahead < 0 || lookahead > UINT16_MAX)
        return studioCodecUnsupported;
    state->preSkip = static_cast<uint32_t>(lookahead);

    std::random_device random;
    if (ogg_stream_init(&state->stream, static_cast<int>(random())) != 0)
        return studioCodecResourceLimit;
    state->streamReady = true;

    StudioCodecResult result = state->file.open(path, creation);
    if (result != studioCodecOk)
        return result;
    result = state->writeHeaders();
    // [state] deletes the file it created.
    if (result != studioCodecOk)
        return result;
    mState = std::move(state);
    return studioCodecOk;
}

StudioCodecResult OpusFileEncoder::encode(const int32_t *samples,
                                          uint32_t frameCount)
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    State &state = *mState;
    while (frameCount > 0)
    {
        const uint32_t frames =
            std::min(frameCount, packetFrames - state.pendingFrames);
        const size_t count = static_cast<size_t>(frames) * state.channels;
        float *target =
            &state.pending[static_cast<size_t>(state.pendingFrames) *
                           state.channels];
        for (size_t i = 0; i < count; ++i)
            target[i] = pcm24ToFloat(samples[i]);
        samples += count;
        frameCount -= frames;
        state.pendingFrames += frames;
        state.capturedFrames += frames;
        if (state.pendingFrames == packetFrames)
        {
            const StudioCodecResult result = state.encodePending(nullptr);
            if (result != studioCodecOk)
                return result;
        }
    }
    return studioCodecOk;
}

StudioCodecResult OpusFileEncoder::flush()
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    const StudioCodecResult result = mState->writePages(true);
    if (result != studioCodecOk)
        return result;
    return mState->file.flush() ? studioCodecOk : mState->file.error();
}

StudioCodecResult OpusFileEncoder::finish()
{
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    State &state = *mState;
    // The decoder drops preSkip frames from the start, so that many more have
    // to come out at the end. At least one packet is always left to encode
    // (the pre-skip is above zero), and it carries the end of the stream.
    const int64_t endGranule =
        static_cast<int64_t>(state.preSkip + state.capturedFrames);
    StudioCodecResult result = studioCodecOk;
    do
    {
        std::fill(state.pending.begin() +
                      static_cast<std::ptrdiff_t>(
                          static_cast<size_t>(state.pendingFrames) *
                          state.channels),
                  state.pending.end(), 0.0f);
        const bool last = state.encodedFrames + packetFrames >= endGranule;
        result = state.encodePending(last ? &endGranule : nullptr);
        if (last)
            break;
    } while (result == studioCodecOk);
    if (result == studioCodecOk && !state.file.commit())
        result = state.file.error();
    if (result != studioCodecOk)
        state.file.discard();
    mState.reset();
    return result;
}

#else

struct OpusFileEncoder::State
{
};

StudioCodecResult OpusFileEncoder::open(const std::string &, unsigned int,
                                        unsigned int, StudioFileCreation)
{
    return studioCodecUnsupported;
}

StudioCodecResult OpusFileEncoder::encode(const int32_t *, uint32_t)
{
    return studioCodecUnsupported;
}

StudioCodecResult OpusFileEncoder::flush()
{
    return studioCodecUnsupported;
}

StudioCodecResult OpusFileEncoder::finish()
{
    return studioCodecUnsupported;
}

#endif

OpusFileEncoder::OpusFileEncoder() = default;
OpusFileEncoder::~OpusFileEncoder() = default;

void OpusFileEncoder::discard() noexcept
{
    mState.reset();
}
