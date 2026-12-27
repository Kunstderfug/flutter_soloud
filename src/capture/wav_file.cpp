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

    uint32_t clampWavSize(uint64_t value)
    {
        return value > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(value);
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
}

bool writeCaptureWavHeader(FILE *file, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample)
{
    if (file == nullptr || sampleRate == 0 || channels == 0 ||
        (bitsPerSample != 24 && bitsPerSample != 32))
        return false;
    const auto blockAlign =
        static_cast<uint16_t>(channels * (bitsPerSample / 8));
    return writeBytes(file, "RIFF", 4) &&
           writeU32le(file, captureWavHeaderBytes - 8) &&
           writeBytes(file, "WAVE", 4) && writeBytes(file, "fmt ", 4) &&
           writeU32le(file, 16) &&
           writeU16le(file, bitsPerSample == 32 ? 3 : 1) &&
           writeU16le(file, static_cast<uint16_t>(channels)) &&
           writeU32le(file, sampleRate) &&
           writeU32le(file, sampleRate * blockAlign) &&
           writeU16le(file, blockAlign) &&
           writeU16le(file, static_cast<uint16_t>(bitsPerSample)) &&
           writeBytes(file, "data", 4) && writeU32le(file, 0);
}

bool finalizeCaptureWav(FILE *file, uint64_t dataSizeBytes)
{
    if (file == nullptr)
        return false;
    bool succeeded = seekStudioFile(file, 0, SEEK_END);
    const uint64_t pad = dataSizeBytes & 1;
    if (pad != 0)
    {
        const unsigned char zero = 0;
        succeeded = writeBytes(file, &zero, 1) && succeeded;
    }
    succeeded = seekStudioFile(file, 40, SEEK_SET) && succeeded;
    succeeded = writeU32le(file, clampWavSize(dataSizeBytes)) && succeeded;
    succeeded = seekStudioFile(file, 4, SEEK_SET) && succeeded;
    succeeded = writeU32le(file, clampWavSize(dataSizeBytes + pad +
                                              captureWavHeaderBytes - 8)) &&
                succeeded;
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
    if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0)
        return studioCodecDamagedAudio;

    bool formatSeen = false;
    int64_t position = sizeof(riff);
    while (true)
    {
        uint8_t chunk[8];
        result = readExact(chunk, sizeof(chunk));
        if (result != studioCodecOk)
            return result;
        position += sizeof(chunk);
        const uint32_t size = readU32le(chunk + 4);

        if (memcmp(chunk, "data", 4) == 0)
        {
            if (!formatSeen)
                return studioCodecDamagedAudio;
            const auto available = static_cast<uint64_t>(fileSize - position);
            const uint64_t blockAlign =
                static_cast<uint64_t>(mChannels) * mBytesPerSample;
            // Still the header written at the start of a recording, or a size
            // too large for the field: the audio runs to the end of the file.
            const bool unfinished =
                size == 0 && readU32le(riff + 4) == captureWavHeaderBytes - 8;
            uint64_t dataBytes = size;
            if (unfinished || size == UINT32_MAX)
                dataBytes = available - available % blockAlign;
            else if (size > available || size % blockAlign != 0)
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
