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

    // Whether [tag] is [from] with none, some or all of its bytes already
    // replaced by those of [to], from the first one on.
    bool isTagChange(const uint8_t *tag, const char *from, const char *to)
    {
        int replaced = 0;
        while (replaced < 4 && tag[replaced] == static_cast<uint8_t>(to[replaced]))
            ++replaced;
        return memcmp(tag + replaced, from + replaced,
                      static_cast<size_t>(4 - replaced)) == 0;
    }

    // Whether the first [size] bytes at [bytes] are [from] with none, some or
    // all of them already replaced by those of [to], from the first one on.
    bool isHalfWritten(const uint8_t *bytes, const uint8_t *from,
                       const uint8_t *to, size_t size)
    {
        size_t replaced = 0;
        while (replaced < size && bytes[replaced] == to[replaced])
            ++replaced;
        return memcmp(bytes + replaced, from + replaced, size - replaced) == 0;
    }

    // What finalizeCaptureWav() writes over the JUNK chunk's 28 bytes.
    void putDs64(uint8_t *sizes, uint64_t dataSizeBytes, uint64_t sampleCount)
    {
        putU64le(sizes, captureRiffSize(dataSizeBytes));
        putU64le(sizes + 8, dataSizeBytes);
        putU64le(sizes + 16, sampleCount);
        putU32le(sizes + 24, 0);
    }

    // Whether these 28 bytes are the ones putDs64() writes for some take.
    bool isWholeDs64(const uint8_t *sizes, uint64_t blockAlign)
    {
        const uint64_t dataBytes = readU64le(sizes + 8);
        uint8_t expected[ds64Bytes];
        putDs64(expected, dataBytes, dataBytes / blockAlign);
        return dataBytes != 0 && dataBytes % blockAlign == 0 &&
               memcmp(sizes, expected, sizeof(expected)) == 0;
    }

    // Whether the tags and chunk sizes are where writeCaptureWavHeader() puts
    // them, whatever finalizeCaptureWav() has changed in them so far.
    bool isCaptureLayout(const uint8_t *header)
    {
        return isTagChange(header, "RIFF", "RF64") &&
               memcmp(header + 8, "WAVE", 4) == 0 &&
               isTagChange(header + junkChunkOffset, "JUNK", "ds64") &&
               readU32le(header + junkChunkOffset + 4) == ds64Bytes &&
               memcmp(header + 48, "fmt ", 4) == 0 &&
               readU32le(header + 52) == 16 &&
               memcmp(header + 72, "data", 4) == 0;
    }

    // Whether the format is one writeCaptureWavHeader() writes.
    bool isCaptureFormat(const uint8_t *header)
    {
        const uint32_t tag = readU16le(header + 56);
        const uint32_t channels = readU16le(header + 58);
        const uint32_t sampleRate = readU32le(header + 60);
        const uint32_t blockAlign = readU16le(header + 68);
        const uint32_t bits = readU16le(header + 70);
        const uint64_t expectedByteRate =
            static_cast<uint64_t>(sampleRate) * blockAlign;
        return ((tag == 1 && bits == 24) || (tag == 3 && bits == 32)) &&
               channels != 0 && sampleRate != 0 &&
               blockAlign == channels * (bits / 8) &&
               expectedByteRate <= UINT32_MAX &&
               readU32le(header + 64) == expectedByteRate;
    }

    // Whether finalizeCaptureWav() did not get to the end of this header, so
    // that the sizes in it, and the two tags it changes, may be half written.
    // Only what its writes can leave counts: each of them whole, not begun or
    // cut at any byte, and, after a power cut, a later one without an earlier
    // one. [available] is the number of bytes after the header.
    bool isCutShort(const uint8_t *header, uint64_t available)
    {
        if (!isCaptureLayout(header) || !isCaptureFormat(header))
            return false;
        const uint64_t blockAlign = readU16le(header + 68);
        const uint64_t dataBytes = available - available % blockAlign;
        const uint8_t none[ds64Bytes] = {};
        const uint8_t inDs64[4] = {0xff, 0xff, 0xff, 0xff};

        // The tag and the RIFF size are one write: no size without the tag.
        const bool rf64 = memcmp(header, "RF64", 4) == 0;
        uint8_t startSize[4];
        putU32le(startSize, captureWavHeaderBytes - 8);
        if (rf64 ? !isHalfWritten(header + riffSizeOffset, startSize, inDs64, 4)
                 : memcmp(header + riffSizeOffset, startSize, 4) != 0)
            return false;

        // So are the ds64 tag and its sizes.
        const uint8_t *sizes = header + junkChunkOffset + 8;
        const bool ds64 = memcmp(header + junkChunkOffset, "ds64", 4) == 0;
        const bool wholeDs64 = ds64 && isWholeDs64(sizes, blockAlign);
        uint8_t expected[ds64Bytes];
        putDs64(expected, dataBytes, dataBytes / blockAlign);
        if (!wholeDs64 &&
            !isHalfWritten(sizes, none, ds64 ? expected : none, ds64Bytes))
            return false;

        const uint8_t *dataSize = header + dataSizeOffset;
        const uint32_t size = readU32le(dataSize);
        // An RF64 with whole sizes is finished, unless its data size is cut.
        if (rf64 && wholeDs64 &&
            (size == 0 || size == UINT32_MAX || readU64le(sizes + 8) == size))
            return false;
        if (isHalfWritten(dataSize, none, inDs64, 4))
            return true;
        // A take that stays a RIFF gets its data size there. A whole one may
        // not match the file, whose last bytes a power cut can lose.
        uint8_t ownSize[4];
        putU32le(ownSize, static_cast<uint32_t>(dataBytes));
        return memcmp(header, "RIFF", 4) == 0 &&
               memcmp(header + junkChunkOffset, "JUNK", 4) == 0 &&
               (isHalfWritten(dataSize, none, ownSize, 4) ||
                size % blockAlign == 0);
    }

    // The data size of a header that isCutShort(): the one in its ds64 chunk if
    // that is whole and fits the file, otherwise all whole frames there are.
    uint64_t cutShortDataBytes(const uint8_t *header, uint64_t available,
                               uint64_t blockAlign)
    {
        const uint8_t *ds64 = header + junkChunkOffset;
        const uint64_t dataBytes = readU64le(ds64 + 16);
        if (memcmp(ds64, "ds64", 4) == 0 && dataBytes <= available &&
            isWholeDs64(ds64 + 8, blockAlign))
            return dataBytes;
        return available - available % blockAlign;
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
        // fails, even partway, ends the change there: CaptureWavReader still
        // reads the file.
        uint8_t ds64[8 + ds64Bytes] = {'d', 's', '6', '4'};
        putU32le(ds64 + 4, ds64Bytes);
        putDs64(ds64 + 8, dataSizeBytes, sampleCount);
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

    uint8_t header[captureWavHeaderBytes] = {};
    bool cutShort = false;
    // Its sizes are still the ones from the start, but the rest of it is not
    // what a recording leaves: they don't say how much audio there is.
    bool damagedStart = false;
    StudioCodecResult result = studioCodecOk;
    if (fileSize >= static_cast<int64_t>(sizeof(header)))
    {
        result = readExact(header, sizeof(header));
        if (result != studioCodecOk)
            return result;
        cutShort = isCutShort(
            header, static_cast<uint64_t>(fileSize) - sizeof(header));
        damagedStart = !cutShort && isCaptureLayout(header) &&
                       memcmp(header, "RIFF", 4) == 0 &&
                       readU32le(header + riffSizeOffset) ==
                           captureWavHeaderBytes - 8;
        if (!seekStudioFile(mFile, 0, SEEK_SET))
            return studioFileErrorFromErrno(errno);
    }

    uint8_t riff[12];
    result = readExact(riff, sizeof(riff));
    if (result != studioCodecOk)
        return result;
    const bool rf64 = memcmp(riff, "RF64", 4) == 0;
    if (!cutShort && ((!rf64 && memcmp(riff, "RIFF", 4) != 0) ||
                      memcmp(riff + 8, "WAVE", 4) != 0))
        return studioCodecDamagedAudio;
    const uint32_t riffSize = readU32le(riff + 4);

    bool formatSeen = false;
    bool firstChunk = true;
    // An RF64's data size, from its ds64 chunk.
    uint64_t rf64DataBytes = 0;
    int64_t position = sizeof(riff);
    while (true)
    {
        uint8_t chunk[8];
        result = readExact(chunk, sizeof(chunk));
        if (result != studioCodecOk)
            return result;
        position += sizeof(chunk);
        const uint32_t size = readU32le(chunk + 4);

        // An RF64 starts with its ds64 chunk. A take whose change to RF64 was
        // cut short may still have the room left for it there.
        if (rf64 && firstChunk && !cutShort)
        {
            uint8_t sizes[ds64Bytes];
            if (memcmp(chunk, "ds64", 4) != 0 || size < sizeof(sizes))
                return studioCodecDamagedAudio;
            result = readExact(sizes, sizeof(sizes));
            if (result != studioCodecOk)
                return result;
            rf64DataBytes = readU64le(sizes + 8);
        }
        firstChunk = false;

        if (memcmp(chunk, "data", 4) == 0)
        {
            const auto available = static_cast<uint64_t>(fileSize - position);
            const bool mismatchedStart =
                !cutShort && !rf64 &&
                riffSize == captureWavHeaderBytes - 8 &&
                position == static_cast<int64_t>(captureWavHeaderBytes) &&
                (available > 0 || size != 0);
            if (!formatSeen || damagedStart || mismatchedStart)
                return studioCodecDamagedAudio;
            const uint64_t blockAlign =
                static_cast<uint64_t>(mChannels) * mBytesPerSample;
            const bool sizeUnset = size == 0 || size == UINT32_MAX;
            // Still the older header written at the start of a recording, or a
            // size too large for the field: the audio runs to the end.
            const bool unfinished =
                size == 0 && !rf64 &&
                riffSize == legacyCaptureWavHeaderBytes - 8;
            // No size anywhere in an RF64, and not one of our own cut short.
            if (rf64 && !cutShort && sizeUnset && rf64DataBytes == 0 &&
                available > 0)
                return studioCodecDamagedAudio;
            uint64_t dataBytes = size;
            if (cutShort)
                dataBytes = cutShortDataBytes(header, available, blockAlign);
            else if (rf64DataBytes != 0 && sizeUnset)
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
