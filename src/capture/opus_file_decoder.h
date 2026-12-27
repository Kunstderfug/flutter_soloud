#pragma once

#include "fork/studio_codec_types.h"

#include <cstdint>
#include <memory>
#include <string>

// Decodes a mono or stereo Ogg Opus file in bounded memory, trimmed to its
// exact length (RFC 7845). open() first walks the whole file without decoding
// it, so a damaged, cut short or wrongly labelled file is refused before any
// audio comes out. Strict on purpose: audio must start at granule 0, every
// page's granule must match its packets, and the last page must end the
// stream. Without the Xiph libraries open() returns studioCodecUnsupported.
class OpusFileDecoder
{
public:
    OpusFileDecoder();
    ~OpusFileDecoder();

    StudioCodecResult open(const std::string &path, StudioOpusInfo *info);
    // Up to [maxFrames] interleaved frames. Fills the buffer unless the end
    // comes first; 0 frames means the end.
    StudioCodecResult read(float *samples, uint32_t maxFrames,
                           uint32_t *framesRead);
    // Frames decoded so far, before trimming.
    uint64_t rawDecodedFrames() const;

private:
    struct State;
    std::unique_ptr<State> mState;
};
