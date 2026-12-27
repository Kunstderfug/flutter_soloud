#include "opus_file_decoder.h"

#include "studio_file.h"

#if !defined(NO_XIPH_LIBS)
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ogg/ogg.h>
#include <vector>
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

namespace
{
    constexpr opus_int32 decodeRate = 48000;
    constexpr int maxPacketFrames = 5760; // 120 ms, the longest Opus packet
    constexpr size_t readChunkBytes = 16384;
    // Largest unfinished packet kept in memory (cover art in the tags).
    constexpr size_t maxPacketBytes = 16 * 1024 * 1024;

    // Reads the packets of a file that holds exactly one Opus stream, checking
    // the structure as it goes.
    class OpusPacketReader
    {
    public:
        ~OpusPacketReader()
        {
            if (mStreamReady)
                ogg_stream_clear(&mStream);
            ogg_sync_clear(&mSync);
            if (mFile != nullptr)
                fclose(mFile);
        }

        OpusPacketReader() { ogg_sync_init(&mSync); }
        OpusPacketReader(const OpusPacketReader &) = delete;
        OpusPacketReader &operator=(const OpusPacketReader &) = delete;

        // Opens the file and reads both header packets.
        StudioCodecResult open(const std::string &path)
        {
            errno = 0;
            mFile = openStudioFile(path, "rb");
            if (mFile == nullptr)
                return studioFileErrorFromErrno(errno);

            ogg_packet packet;
            bool end = false;
            StudioCodecResult result = nextPacket(&packet, &end);
            if (result != studioCodecOk)
                return result;
            result = parseHead(packet);
            if (result != studioCodecOk)
                return result;
            result = nextPacket(&packet, &end);
            if (result != studioCodecOk)
                return result;
            // Audio starts on the page after the tags.
            if (packet.bytes < 8 || memcmp(packet.packet, "OpusTags", 8) != 0 ||
                mPacketsLeftInPage != 0)
                return studioCodecDamagedAudio;
            if (mPageGranule != 0)
                return studioCodecMalformedGranule;
            mInAudio = true;
            return studioCodecOk;
        }

        // The next audio packet and its length; [end] after the last one.
        StudioCodecResult next(ogg_packet *packet, int *frames, bool *end)
        {
            const StudioCodecResult result = nextPacket(packet, end);
            if (result != studioCodecOk || *end)
                return result;
            *frames = packet->bytes > 0
                          ? opus_packet_get_nb_samples(
                                packet->packet,
                                static_cast<opus_int32>(packet->bytes),
                                decodeRate)
                          : -1;
            if (*frames <= 0 || *frames > maxPacketFrames)
                return studioCodecDamagedAudio;
            mFrames += *frames;
            if (mPacketsLeftInPage == 0)
            {
                // Only the last page may end before its packets do, and only
                // within that page.
                const bool valid =
                    mPageEndsStream
                        ? mPageGranule >= mPageStartFrames &&
                              mPageGranule <= mFrames
                        : mPageGranule == mFrames;
                if (!valid)
                    return studioCodecMalformedGranule;
                mPageStartFrames = mFrames;
            }
            return studioCodecOk;
        }

        unsigned int channels() const { return mChannels; }
        unsigned int preSkip() const { return mPreSkip; }
        int gain() const { return mGain; }
        int64_t frames() const { return mFrames; }
        int64_t finalGranule() const { return mPageGranule; }

    private:
        StudioCodecResult parseHead(const ogg_packet &packet)
        {
            const unsigned char *data = packet.packet;
            if (packet.bytes < 8 || memcmp(data, "OpusHead", 8) != 0)
                return studioCodecUnsupported; // Ogg, but not Opus
            if (packet.bytes < 19 || mPacketsLeftInPage != 0)
                return studioCodecDamagedAudio;
            if ((data[8] & 0xf0) != 0 || data[9] > 2 || data[18] != 0)
                return studioCodecUnsupported;
            if (data[9] == 0)
                return studioCodecDamagedAudio;
            if (mPageGranule != 0)
                return studioCodecMalformedGranule;
            mChannels = data[9];
            mPreSkip = static_cast<unsigned int>(data[10]) |
                       (static_cast<unsigned int>(data[11]) << 8);
            const int gain = data[16] | (data[17] << 8);
            mGain = gain >= 0x8000 ? gain - 0x10000 : gain;
            return studioCodecOk;
        }

        StudioCodecResult nextPacket(ogg_packet *packet, bool *end)
        {
            *end = false;
            while (true)
            {
                if (mPacketsLeftInPage > 0)
                {
                    if (ogg_stream_packetout(&mStream, packet) != 1)
                        return studioCodecDamagedAudio;
                    --mPacketsLeftInPage;
                    return studioCodecOk;
                }
                const StudioCodecResult result = nextPage(end);
                if (result != studioCodecOk || *end)
                    return result;
            }
        }

        StudioCodecResult nextPage(bool *end)
        {
            ogg_page page;
            while (true)
            {
                const int found = ogg_sync_pageout(&mSync, &page);
                if (found == 1)
                    break;
                if (found < 0)
                    return studioCodecDamagedAudio;
                char *buffer =
                    ogg_sync_buffer(&mSync, static_cast<long>(readChunkBytes));
                if (buffer == nullptr)
                    return studioCodecResourceLimit;
                errno = 0;
                const size_t bytes = fread(buffer, 1, readChunkBytes, mFile);
                if (bytes == 0)
                {
                    if (ferror(mFile) != 0)
                        return studioFileErrorFromErrno(errno);
                    return endOfFile(end);
                }
                mBytesRead += bytes;
                ogg_sync_wrote(&mSync, static_cast<long>(bytes));
            }
            mBytesInPages += static_cast<uint64_t>(page.header_len) +
                             static_cast<uint64_t>(page.body_len);

            if (!mStreamReady)
            {
                if (ogg_page_bos(&page) == 0)
                    return studioCodecDamagedAudio;
                if (ogg_stream_init(&mStream, ogg_page_serialno(&page)) != 0)
                    return studioCodecResourceLimit;
                mStreamReady = true;
            }
            else if (mPageEndsStream || ogg_page_bos(&page) != 0 ||
                     ogg_page_serialno(&page) != mStream.serialno)
            {
                // Another stream follows or runs alongside: valid Ogg, but
                // not one take.
                return ogg_page_bos(&page) != 0 ? studioCodecUnsupported
                                                : studioCodecDamagedAudio;
            }
            if (ogg_page_pageno(&page) != mNextPage++ ||
                ogg_stream_pagein(&mStream, &page) != 0)
                return studioCodecDamagedAudio;
            mPageEndsStream = ogg_page_eos(&page) != 0;
            mPacketsLeftInPage = ogg_page_packets(&page);

            const int64_t granule = ogg_page_granulepos(&page);
            if (mPacketsLeftInPage == 0)
            {
                // A page inside one long packet has no position of its own.
                mUnfinishedBytes += static_cast<size_t>(page.body_len);
                if (mUnfinishedBytes > maxPacketBytes)
                    return studioCodecResourceLimit;
                if (mPageEndsStream
                        ? granule != mFrames || !mInAudio
                        : granule != -1)
                    return studioCodecMalformedGranule;
            }
            else
            {
                mUnfinishedBytes = 0;
                if (granule < 0)
                    return studioCodecMalformedGranule;
            }
            if (granule >= 0)
                mPageGranule = granule;
            return studioCodecOk;
        }

        StudioCodecResult endOfFile(bool *end)
        {
            if (!mStreamReady)
                return studioCodecDamagedAudio;
            // Without a last page the exact length is not known.
            if (!mPageEndsStream)
                return studioCodecMalformedGranule;
            // Bytes after the last page that are no page.
            if (mBytesRead != mBytesInPages)
                return studioCodecDamagedAudio;
            *end = true;
            return mInAudio ? studioCodecOk : studioCodecMalformedGranule;
        }

        FILE *mFile = nullptr;
        ogg_sync_state mSync;
        ogg_stream_state mStream{};
        bool mStreamReady = false;
        bool mInAudio = false;
        long mNextPage = 0;
        int mPacketsLeftInPage = 0;
        bool mPageEndsStream = false;
        int64_t mPageGranule = 0;
        int64_t mPageStartFrames = 0;
        int64_t mFrames = 0;
        uint64_t mBytesRead = 0;
        uint64_t mBytesInPages = 0;
        size_t mUnfinishedBytes = 0;
        unsigned int mChannels = 0;
        unsigned int mPreSkip = 0;
        int mGain = 0;
    };
}

struct OpusFileDecoder::State
{
    std::unique_ptr<OpusPacketReader> reader;
    OpusDecoder *decoder = nullptr;
    StudioOpusInfo info{};
    std::vector<float> packet;
    // Playable frames of the current packet not handed out yet.
    uint32_t packetOffset = 0;
    uint32_t packetEnd = 0;
    uint64_t rawFrames = 0;
    bool finished = false;
    StudioCodecResult error = studioCodecOk;

    ~State()
    {
        if (decoder != nullptr)
            opus_decoder_destroy(decoder);
    }

    // Decodes the next packet, or sets [finished].
    StudioCodecResult decodeNext()
    {
        ogg_packet oggPacket;
        int frames = 0;
        const StudioCodecResult result =
            reader->next(&oggPacket, &frames, &finished);
        if (result != studioCodecOk)
            return result;
        if (finished)
            return rawFrames == info.rawDecodedFrames
                       ? studioCodecOk
                       : studioCodecDamagedAudio;
        const int decoded = opus_decode_float(
            decoder, oggPacket.packet,
            static_cast<opus_int32>(oggPacket.bytes), packet.data(),
            maxPacketFrames, 0);
        if (decoded != frames)
            return decoded == OPUS_ALLOC_FAIL ? studioCodecResourceLimit
                                              : studioCodecDamagedAudio;
        // Keep only frames between the pre-skip and the last granule.
        const uint64_t start = rawFrames;
        const auto end = static_cast<uint64_t>(info.finalGranule);
        const auto count = static_cast<uint64_t>(frames);
        rawFrames += count;
        packetOffset = static_cast<uint32_t>(
            start >= info.preSkip ? 0
                                  : std::min(count, info.preSkip - start));
        packetEnd =
            static_cast<uint32_t>(end <= start ? 0 : std::min(count, end - start));
        packetOffset = std::min(packetOffset, packetEnd);
        return studioCodecOk;
    }
};

StudioCodecResult OpusFileDecoder::open(const std::string &path,
                                        StudioOpusInfo *info)
{
    if (mState != nullptr || info == nullptr)
        return studioCodecInvalidArgument;
    auto state = std::make_unique<State>();
    {
        OpusPacketReader scan;
        StudioCodecResult result = scan.open(path);
        ogg_packet packet;
        int frames = 0;
        bool end = false;
        while (result == studioCodecOk && !end)
            result = scan.next(&packet, &frames, &end);
        if (result != studioCodecOk)
            return result;
        const int64_t finalGranule = scan.finalGranule();
        if (finalGranule < static_cast<int64_t>(scan.preSkip()))
            return studioCodecMalformedGranule;
        state->info.sampleRate = static_cast<uint32_t>(decodeRate);
        state->info.channels = scan.channels();
        state->info.preSkip = scan.preSkip();
        state->info.finalGranule = finalGranule;
        state->info.rawDecodedFrames = static_cast<uint64_t>(scan.frames());
        state->info.endTrim =
            static_cast<uint64_t>(scan.frames() - finalGranule);
        state->info.playableFrames =
            static_cast<uint64_t>(finalGranule) - scan.preSkip();
    }

    state->packet.resize(static_cast<size_t>(maxPacketFrames) *
                         state->info.channels);
    int error = OPUS_OK;
    state->decoder = opus_decoder_create(
        decodeRate, static_cast<int>(state->info.channels), &error);
    if (state->decoder == nullptr || error != OPUS_OK)
        return studioCodecResourceLimit;
    state->reader = std::make_unique<OpusPacketReader>();
    const StudioCodecResult result = state->reader->open(path);
    if (result != studioCodecOk)
        return result;
    // The file may have been replaced since the scan.
    if (state->reader->channels() != state->info.channels ||
        state->reader->preSkip() != state->info.preSkip)
        return studioCodecDamagedAudio;
    if (opus_decoder_ctl(state->decoder,
                         OPUS_SET_GAIN(state->reader->gain())) != OPUS_OK)
        return studioCodecDamagedAudio;
    *info = state->info;
    mState = std::move(state);
    return studioCodecOk;
}

StudioCodecResult OpusFileDecoder::read(float *samples, uint32_t maxFrames,
                                        uint32_t *framesRead)
{
    *framesRead = 0;
    if (mState == nullptr)
        return studioCodecInvalidArgument;
    State &state = *mState;
    const size_t channels = state.info.channels;
    while (*framesRead < maxFrames && state.error == studioCodecOk)
    {
        if (state.packetOffset == state.packetEnd)
        {
            if (state.finished)
                break;
            state.error = state.decodeNext();
            continue;
        }
        const uint32_t frames = std::min(maxFrames - *framesRead,
                                         state.packetEnd - state.packetOffset);
        memcpy(samples + *framesRead * channels,
               &state.packet[state.packetOffset * channels],
               frames * channels * sizeof(float));
        state.packetOffset += frames;
        *framesRead += frames;
    }
    return state.error;
}

uint64_t OpusFileDecoder::rawDecodedFrames() const
{
    return mState == nullptr ? 0 : mState->rawFrames;
}

#else

struct OpusFileDecoder::State
{
};

StudioCodecResult OpusFileDecoder::open(const std::string &, StudioOpusInfo *)
{
    return studioCodecUnsupported;
}

StudioCodecResult OpusFileDecoder::read(float *, uint32_t,
                                        uint32_t *framesRead)
{
    *framesRead = 0;
    return studioCodecUnsupported;
}

uint64_t OpusFileDecoder::rawDecodedFrames() const
{
    return 0;
}

#endif

OpusFileDecoder::OpusFileDecoder() = default;
OpusFileDecoder::~OpusFileDecoder() = default;
