#pragma once

#include "studio_file.h"

#include <cstdint>
#include <memory>
#include <string>

// Writes a FLAC file through a file this code owns, so the audio so far can be
// flushed while recording and every write failure is known. Without the Xiph
// libraries open() returns studioCodecUnsupported.
class FlacFileEncoder
{
public:
    FlacFileEncoder();
    ~FlacFileEncoder();

    // A failed open leaves no file behind.
    StudioCodecResult open(const std::string &path, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample);
    StudioCodecResult encode(const int32_t *samples, uint32_t frameCount);
    // Pushes finished FLAC frames to the file. The encoder keeps its current
    // partial block, which the next samples complete.
    StudioCodecResult flush();
    // Ends the stream and closes the file. Call once; the caller deletes the
    // file after a failure.
    StudioCodecResult finish();

private:
    struct State;
    std::unique_ptr<State> mState;
};
