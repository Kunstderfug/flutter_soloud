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

    // The rates every FLAC player has to take (the streamable subset), which
    // are also the only ones libFLAC writes here.
    static bool supportsSampleRate(unsigned int sampleRate);

    // A failed open leaves no file behind, and one that was there untouched.
    StudioCodecResult open(const std::string &path, unsigned int sampleRate,
                           unsigned int channels, unsigned int bitsPerSample,
                           StudioFileCreation creation = studioFileNew);
    StudioCodecResult encode(const int32_t *samples, uint32_t frameCount);
    // Pushes finished FLAC frames to the file. The encoder keeps its current
    // partial block, which the next samples complete.
    StudioCodecResult flush();
    // Ends the stream and closes the file, or deletes it after a failure. Call
    // once.
    StudioCodecResult finish();
    // Closes and deletes the file, as destroying an unfinished encoder does.
    // Never deletes another file that has taken its place since.
    void discard() noexcept;

private:
    struct State;
    std::unique_ptr<State> mState;
};
