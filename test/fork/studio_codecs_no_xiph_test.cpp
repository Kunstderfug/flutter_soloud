// In a build without the Xiph libraries every Studio codec says so, and
// capture refuses the FLAC and Opus mirrors before anything is opened.
#include "../../src/capture/capture_format.h"
#include "../../src/capture/capture_mirror.h"
#include "../../src/fork/fork_bindings.h"

#include <cassert>

int main()
{
    StudioOpusInfo info{};
    uint64_t handle = 1;
    assert(studioEncodeWavToFlac("a.wav", "a.flac", 24) ==
           studioCodecUnsupported);
    assert(studioEncodeWavToOpus("a.wav", "a.opus", 128000) ==
           studioCodecUnsupported);
    assert(studioOpusDecoderOpen("a.opus", &handle, &info) ==
           studioCodecUnsupported);
    assert(handle == 0);
    assert(studioCountOpusFrames("a.opus", &info) == studioCodecUnsupported);

    CaptureFormat format;
    format.wavBitsPerSample = 24;
    format.mirrorBitsPerSample = 24;
    format.mirrorBitrate = 128000;
    assert(validateCaptureFormat(format, 48000, 1, "a.wav", "") == noError);
    for (const unsigned int mirror : {captureMirrorFlac, captureMirrorOpus})
    {
        format.mirrorFormat = mirror;
        assert(validateCaptureFormat(format, 48000, 1, "a.wav", "a.m") ==
               xiphLibsNotFound);
        CaptureMirror unavailable;
        assert(unavailable.prepare("a.m", format, 48000, 1));
        assert(!unavailable.active());
        assert(unavailable.failed());
    }
    return 0;
}
