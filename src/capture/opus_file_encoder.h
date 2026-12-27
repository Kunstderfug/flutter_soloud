#pragma once

#include "studio_file.h"

#include <cstdint>
#include <memory>
#include <string>

constexpr unsigned int studioOpusSampleRate = 48000;

// Writes a 48 kHz mono or stereo Ogg Opus file (RFC 7845), page by page as
// packets complete, so memory stays the same for any length. The last page's
// granule position gives the exact length: pre-skip + frames encoded. Without
// the Xiph libraries open() returns studioCodecUnsupported.
class OpusFileEncoder
{
public:
    OpusFileEncoder();
    ~OpusFileEncoder();

    // The bitrates Opus documents for one or two channels.
    static bool supportsBitrate(unsigned int bitrate);

    // A failed open leaves no file behind, and one that was there untouched.
    StudioCodecResult open(const std::string &path, unsigned int channels,
                           unsigned int bitrate,
                           StudioFileCreation creation = studioFileNew);
    // Signed 24-bit samples, encoded as sample / 2^23.
    StudioCodecResult encode(const int32_t *samples, uint32_t frameCount);
    // Writes every finished packet out as a page and flushes the file. Frames
    // that do not fill a packet yet stay for the next samples: nothing is
    // padded or dropped.
    StudioCodecResult flush();
    // Encodes the rest, ends the stream and closes the file, or deletes it
    // after a failure. Call once.
    StudioCodecResult finish();
    // Closes and deletes the file, as destroying an unfinished encoder does.
    // Never deletes another file that has taken its place since.
    void discard() noexcept;

private:
    struct State;
    std::unique_ptr<State> mState;
};
