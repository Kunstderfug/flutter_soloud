#include "wav_file.h"

#include "pcm24.h"
#include "studio_file.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace
{
    bool writeBytes(FILE *file, const void *data, size_t size)
    {
        return file != nullptr && fwrite(data, 1, size, file) == size;
    }

    bool writeU16le(FILE *file, uint16_t value)
    {
        const unsigned char bytes[2] = {
            static_cast<unsigned char>(value & 0xff),
            static_cast<unsigned char>((value >> 8) & 0xff),
        };
        return writeBytes(file, bytes, sizeof(bytes));
    }

    bool writeU32le(FILE *file, uint32_t value)
    {
        const unsigned char bytes[4] = {
            static_cast<unsigned char>(value & 0xff),
            static_cast<unsigned char>((value >> 8) & 0xff),
            static_cast<unsigned char>((value >> 16) & 0xff),
            static_cast<unsigned char>((value >> 24) & 0xff),
        };
        return writeBytes(file, bytes, sizeof(bytes));
    }

    void putU32le(uint8_t *bytes, uint32_t value)
    {
        for (int i = 0; i < 4; ++i)
            bytes[i] = static_cast<uint8_t>(value >> (8 * i));
    }

    void putU64le(uint8_t *bytes, uint64_t value)
    {
        putU32le(bytes, static_cast<uint32_t>(value));
        putU32le(bytes + 4, static_cast<uint32_t>(value >> 32));
    }

    // Where the fields finalizeCaptureWav() fills in are (see wav_file.h).
    constexpr int64_t riffSizeOffset = 4;
    constexpr int64_t junkChunkOffset = 12;
    constexpr int64_t dataSizeOffset = captureWavHeaderBytes - 4;
    // The sizes and the table length of a ds64 chunk with an empty table.
    constexpr uint32_t ds64Bytes = 28;

    // On its way to the system before the next write starts.
    bool writeAt(FILE *file, int64_t offset, const void *data, size_t size)
    {
        return seekStudioFile(file, offset, SEEK_SET) &&
               writeBytes(file, data, size) && fflush(file) == 0;
    }

    // The RIFF size of a finished take: all after its own field, pad included.
    uint64_t captureRiffSize(uint64_t dataSizeBytes)
    {
        return dataSizeBytes + (dataSizeBytes & 1) + captureWavHeaderBytes - 8;
    }

    uint32_t readU16le(const uint8_t *bytes)
    {
        return static_cast<uint32_t>(bytes[0]) |
               (static_cast<uint32_t>(bytes[1]) << 8);
    }

    uint32_t readU32le(const uint8_t *bytes)
    {
        return readU16le(bytes) | (readU16le(bytes + 2) << 16);
    }

    uint64_t readU64le(const uint8_t *bytes)
    {
        return readU32le(bytes) |
               (static_cast<uint64_t>(readU32le(bytes + 4)) << 32);
    }
}

bool writeCaptureWavHeader(FILE *file, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample)
{
    if (file == nullptr || sampleRate == 0 || channels == 0 ||
        (bitsPerSample != 24 && bitsPerSample != 32))
        return false;
    const auto blockAlign =
        static_cast<uint16_t>(channels * (bitsPerSample / 8));
    const uint8_t junk[ds64Bytes] = {};
    return writeBytes(file, "RIFF", 4) &&
           writeU32le(file, captureWavHeaderBytes - 8) &&
           writeBytes(file, "WAVE", 4) && writeBytes(file, "JUNK", 4) &&
           writeU32le(file, ds64Bytes) &&
           writeBytes(file, junk, sizeof(junk)) &&
           writeBytes(file, "fmt ", 4) &&
           writeU32le(file, 16) &&
           writeU16le(file, bitsPerSample == 32 ? 3 : 1) &&
           writeU16le(file, static_cast<uint16_t>(channels)) &&
           writeU32le(file, sampleRate) &&
           writeU32le(file, sampleRate * blockAlign) &&
           writeU16le(file, blockAlign) &&
           writeU16le(file, static_cast<uint16_t>(bitsPerSample)) &&
           writeBytes(file, "data", 4) && writeU32le(file, 0);
}

bool captureWavNeedsRf64(uint64_t dataSizeBytes)
{
    return dataSizeBytes > UINT32_MAX ||
           captureRiffSize(dataSizeBytes) > UINT32_MAX;
}

bool finalizeCaptureWav(FILE *file, uint64_t dataSizeBytes,
                        uint64_t sampleCount)
{
    if (file == nullptr)
        return false;
    bool succeeded = seekStudioFile(file, 0, SEEK_END);
    if ((dataSizeBytes & 1) != 0)
    {
        const unsigned char zero = 0;
        succeeded = writeBytes(file, &zero, 1) && succeeded;
    }
    const uint64_t riffSize = captureRiffSize(dataSizeBytes);
    if (!captureWavNeedsRf64(dataSizeBytes))
    {
        uint8_t size[4];
        putU32le(size, static_cast<uint32_t>(dataSizeBytes));
        succeeded = writeAt(file, dataSizeOffset, size, 4) && succeeded;
        putU32le(size, static_cast<uint32_t>(riffSize));
        succeeded = writeAt(file, riffSizeOffset, size, 4) && succeeded;
    }
    else
    {
        // The 64-bit sizes first, then the data size that points to them, and
        // the RF64 tag last. Each needs the one before it, so a write that
        // fails ends the change there: CaptureWavReader still reads the file.
        uint8_t ds64[8 + ds64Bytes] = {'d', 's', '6', '4'};
        putU32le(ds64 + 4, ds64Bytes);
        putU64le(ds64 + 8, riffSize);
        putU64le(ds64 + 16, dataSizeBytes);
        putU64le(ds64 + 24, sampleCount);
        const uint8_t inDs64[4] = {0xff, 0xff, 0xff, 0xff};
        const uint8_t rf64[8] = {'R', 'F', '6', '4', 0xff, 0xff, 0xff, 0xff};
        succeeded = writeAt(file, junkChunkOffset, ds64, sizeof(ds64)) &&
                    writeAt(file, dataSizeOffset, inDs64, sizeof(inDs64)) &&
                    writeAt(file, 0, rf64, sizeof(rf64)) && succeeded;
    }
    succeeded = seekStudioFile(file, 0, SEEK_END) && succeeded;
    succeeded = fflush(file) == 0 && succeeded;
    return succeeded;
}

CaptureWavReader::~CaptureWavReader()
{
    if (mFile != nullptr)
        fclose(mFile);
}

StudioCodecResult CaptureWavReader::readExact(void *data, size_t size)
{
    errno = 0;
    if (fread(data, 1, size, mFile) == size)
        return studioCodecOk;
    return ferror(mFile) != 0 ? studioFileErrorFromErrno(errno)
                              : studioCodecDamagedAudio;
}

StudioCodecResult CaptureWavReader::open(const std::string &path)
{
    if (mFile != nullptr)
        return studioCodecInvalidArgument;
    errno = 0;
    mFile = openStudioFile(path, "rb");
    if (mFile == nullptr)
        return studioFileErrorFromErrno(errno);
    if (!seekStudioFile(mFile, 0, SEEK_END))
        return studioFileErrorFromErrno(errno);
    const int64_t fileSize = tellStudioFile(mFile);
    if (fileSize < 0 || !seekStudioFile(mFile, 0, SEEK_SET))
        return studioFileErrorFromErrno(errno);

    uint8_t riff[12];
    StudioCodecResult result = readExact(riff, sizeof(riff));
    if (result != studioCodecOk)
        return result;
    const bool rf64 = memcmp(riff, "RF64", 4) == 0;
    if ((!rf64 && memcmp(riff, "RIFF", 4) != 0) ||
        memcmp(riff + 8, "WAVE", 4) != 0)
        return studioCodecDamagedAudio;
    const uint32_t riffSize = readU32le(riff + 4);

    bool formatSeen = false;
    bool firstChunk = true;
    // An RF64's data size, from its ds64 chunk.
    uint64_t rf64DataBytes = 0;
    bool ds64Seen = false;
    int64_t position = sizeof(riff);
    while (true)
    {
        uint8_t chunk[8];
        result = readExact(chunk, sizeof(chunk));
        if (result != studioCodecOk)
            return result;
        position += sizeof(chunk);
        const uint32_t size = readU32le(chunk + 4);

        // An RF64 starts with its ds64 chunk. The one exception is the room
        // left for it in a take's own header, which finalizeCaptureWav() never
        // leaves, but a power cut that kept only some of its writes can.
        // In a RIFF, a ds64 chunk is a change to RF64 that was cut short: it
        // is skipped, and the sizes below say that the audio runs to the end.
        if (rf64 && firstChunk)
        {
            if (memcmp(chunk, "ds64", 4) == 0)
            {
                uint8_t sizes[ds64Bytes];
                if (size < sizeof(sizes))
                    return studioCodecDamagedAudio;
                result = readExact(sizes, sizeof(sizes));
                if (result != studioCodecOk)
                    return result;
                rf64DataBytes = readU64le(sizes + 8);
                ds64Seen = true;
            }
            else if (memcmp(chunk, "JUNK", 4) != 0 || size != ds64Bytes)
            {
                return studioCodecDamagedAudio;
            }
        }
        firstChunk = false;

        if (memcmp(chunk, "data", 4) == 0)
        {
            if (!formatSeen)
                return studioCodecDamagedAudio;
            const auto available = static_cast<uint64_t>(fileSize - position);
            const uint64_t blockAlign =
                static_cast<uint64_t>(mChannels) * mBytesPerSample;
            const bool sizeUnset = size == 0 || size == UINT32_MAX;
            // Still the header written at the start of a recording, or a size
            // too large for the field: the audio runs to the end of the file.
            const bool unfinished =
                size == 0 && (rf64 ? !ds64Seen
                                   : riffSize == captureWavHeaderBytes - 8 ||
                                         riffSize ==
                                             legacyCaptureWavHeaderBytes - 8);
            uint64_t dataBytes = size;
            if (rf64DataBytes != 0 && sizeUnset)
                dataBytes = rf64DataBytes;
            else if (unfinished || size == UINT32_MAX)
                dataBytes = available - available % blockAlign;
            if (dataBytes > available || dataBytes % blockAlign != 0)
                return studioCodecDamagedAudio;
            mFrameCount = dataBytes / blockAlign;
            mFramesLeft = mFrameCount;
            return studioCodecOk;
        }

        if (memcmp(chunk, "fmt ", 4) == 0)
        {
            uint8_t format[16];
            if (formatSeen || size < sizeof(format))
                return studioCodecDamagedAudio;
            result = readExact(format, sizeof(format));
            if (result != studioCodecOk)
                return result;
            const uint32_t tag = readU16le(format);
            const uint32_t bits = readU16le(format + 14);
            mChannels = readU16le(format + 2);
            mSampleRate = readU32le(format + 4);
            if (mChannels == 0 || mSampleRate == 0)
                return studioCodecDamagedAudio;
            if (mChannels > 2 ||
                !((tag == 1 && bits == 24) || (tag == 3 && bits == 32)))
                return studioCodecUnsupported;
            mBytesPerSample = bits / 8;
            if (readU16le(format + 12) != mChannels * mBytesPerSample)
                return studioCodecDamagedAudio;
            formatSeen = true;
        }

        position += static_cast<int64_t>(size) + (size & 1);
        if (position > fileSize)
            return studioCodecDamagedAudio;
        if (!seekStudioFile(mFile, position, SEEK_SET))
            return studioFileErrorFromErrno(errno);
    }
}

StudioCodecResult CaptureWavReader::read(int32_t *samples, uint32_t maxFrames,
                                         uint32_t *framesRead)
{
    *framesRead = 0;
    const auto frames =
        static_cast<uint32_t>(std::min<uint64_t>(maxFrames, mFramesLeft));
    if (frames == 0)
        return studioCodecOk;
    const size_t sampleCount = static_cast<size_t>(frames) * mChannels;
    mBytes.resize(sampleCount * mBytesPerSample);
    const StudioCodecResult result = readExact(mBytes.data(), mBytes.size());
    if (result != studioCodecOk)
        return result;
    if (mBytesPerSample == 3)
    {
        for (size_t i = 0; i < sampleCount; ++i)
            samples[i] = unpackPcm24(&mBytes[i * 3]);
    }
    else
    {
        for (size_t i = 0; i < sampleCount; ++i)
        {
            float value;
            memcpy(&value, &mBytes[i * 4], sizeof(value));
            samples[i] = quantizePcm24(value);
        }
    }
    mFramesLeft -= frames;
    *framesRead = frames;
    return studioCodecOk;
}
