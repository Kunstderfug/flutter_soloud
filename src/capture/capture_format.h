#pragma once

#include "capture_models.h"
#include "enums.h"
#include "opus_file_encoder.h"

#include <string>

// Whether the V2 capture exports can record exactly what was asked for.
// Checked before any file or device is opened. invalidParameter: no such
// value. audioFormatNotSupported: values that do not go together.
// xiphLibsNotFound: a FLAC or Opus mirror in a build without those libraries.
inline PlayerErrors validateCaptureFormat(const CaptureFormat &format,
                                          unsigned int sampleRate,
                                          unsigned int channels,
                                          const std::string &filePath,
                                          const std::string &mirrorFilePath)
{
    if (filePath.empty() || sampleRate == 0 || channels < 1 || channels > 2 ||
        (format.wavBitsPerSample != 24 && format.wavBitsPerSample != 32) ||
        format.mirrorFormat > captureMirrorOpus)
        return invalidParameter;
    if (format.mirrorFormat == captureMirrorNone)
        return noError;
    if (mirrorFilePath.empty() || mirrorFilePath == filePath)
        return invalidParameter;

    if (format.mirrorFormat == captureMirrorWavPack)
    {
        const unsigned int bits = format.mirrorBitsPerSample;
        const bool supported =
            bits == 24 ||
            (format.wavBitsPerSample == 32 && (bits == 16 || bits == 32));
        return supported ? noError : audioFormatNotSupported;
    }

    if (format.mirrorFormat == captureMirrorFlac)
    {
        // 655350 Hz is the highest rate FLAC can store.
        if (format.mirrorBitsPerSample != 24 || sampleRate > 655350)
            return audioFormatNotSupported;
    }
    else if (sampleRate != studioOpusSampleRate ||
             !OpusFileEncoder::supportsBitrate(format.mirrorBitrate))
    {
        return audioFormatNotSupported;
    }
#if defined(NO_XIPH_LIBS)
    return xiphLibsNotFound;
#else
    return noError;
#endif
}
