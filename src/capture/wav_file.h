#pragma once

#include "fork/studio_codec_types.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// Bytes before the samples in a WAV written here.
constexpr uint32_t captureWavHeaderBytes = 44;

// The header of a WAV being recorded: 24-bit PCM or 32-bit float, with sizes
// that finalizeCaptureWav() fills in at the end.
bool writeCaptureWavHeader(FILE *file, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample);
// Adds the RIFF pad byte after an odd number of data bytes, writes both sizes
// and flushes. The data size stays exact; only the RIFF size counts the pad.
bool finalizeCaptureWav(FILE *file, uint64_t dataSizeBytes);

// Reads mono or stereo 24-bit PCM or 32-bit float WAV files in chunks. Also
// reads a take whose recording was cut short, where the sizes in the header
// are still the ones written at the start: its audio runs to the end of the
// file.
class CaptureWavReader
{
public:
    CaptureWavReader() = default;
    ~CaptureWavReader();
    CaptureWavReader(const CaptureWavReader &) = delete;
    CaptureWavReader &operator=(const CaptureWavReader &) = delete;

    StudioCodecResult open(const std::string &path);
    // Up to [maxFrames] interleaved frames as signed 24-bit samples; float
    // samples go through quantizePcm24(). 0 frames means the end.
    StudioCodecResult read(int32_t *samples, uint32_t maxFrames,
                           uint32_t *framesRead);

    unsigned int sampleRate() const { return mSampleRate; }
    unsigned int channels() const { return mChannels; }
    uint64_t frameCount() const { return mFrameCount; }

private:
    StudioCodecResult readExact(void *data, size_t size);

    FILE *mFile = nullptr;
    unsigned int mSampleRate = 0;
    unsigned int mChannels = 0;
    unsigned int mBytesPerSample = 0;
    uint64_t mFrameCount = 0;
    uint64_t mFramesLeft = 0;
    std::vector<uint8_t> mBytes;
};
