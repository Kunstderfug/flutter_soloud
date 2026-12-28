#pragma once

#include "fork/studio_codec_types.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// Bytes before the samples in a WAV written here:
//   0  "RIFF", RIFF size, "WAVE"
//  12  "JUNK", 28, 28 zero bytes: room for the ds64 chunk of an RF64
//  48  "fmt ", 16, the format
//  72  "data", data size
constexpr uint32_t captureWavHeaderBytes = 80;
// The same in takes recorded before 27 Dec 2026, which have no JUNK chunk.
constexpr uint32_t legacyCaptureWavHeaderBytes = 44;

// The header of a WAV being recorded: 24-bit PCM or 32-bit float, with sizes
// that finalizeCaptureWav() fills in at the end.
bool writeCaptureWavHeader(FILE *file, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample);
// Whether a take of this many data bytes is too large for the 32-bit sizes of
// a RIFF header. The RIFF size also counts the header and the pad byte, so it
// runs out up to 73 bytes before the data size does.
bool captureWavNeedsRf64(uint64_t dataSizeBytes);
// Adds the RIFF pad byte after an odd number of data bytes, writes the sizes
// and flushes. The data size stays exact; only the RIFF size counts the pad.
// A take too large for RIFF becomes an RF64 (EBU Tech 3306) in place, for
// which [sampleCount] is its length in frames. That takes three writes, in an
// order that leaves a file CaptureWavReader reads in full if the app dies
// between any two of them or partway through one.
bool finalizeCaptureWav(FILE *file, uint64_t dataSizeBytes,
                        uint64_t sampleCount);

// Reads mono or stereo 24-bit PCM or 32-bit float WAV files in chunks, RIFF or
// RF64, of any size. Also reads a take whose recording was cut short, where the
// sizes in the header are still the ones written at the start, and one cut
// short while finalizeCaptureWav() was filling them in or turning it into an
// RF64, even partway through a size or a tag: its audio runs to the end of the
// file. Only the exact 80-byte header above is read that way, with a format
// writeCaptureWavHeader() writes and sizes those writes can leave; any other
// one with its sizes from the start, any other file with half a tag, and an
// RF64 without its ds64 chunk are damaged. The audio of an older take of 4 GiB
// or more, whose RIFF header could not hold its size, also runs to the end of
// the file.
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
