#pragma once

#include "capture_models.h"
#include "enums.h"
#include "flac_file_encoder.h"
#include "opus_file_encoder.h"

#include <cerrno>
#include <cstdio>
#include <string>

// Whether the V2 capture exports can record exactly what was asked for.
// Checked before any file or device is opened. invalidParameter: no such
// value. audioFormatNotSupported: values that do not go together.
// xiphLibsNotFound: a FLAC or Opus mirror in a build without those libraries
// (WavPack has no code of its own: audioFormatNotSupported).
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
#if defined(NO_WAVPACK_LIBS)
        (void)supported;
        return audioFormatNotSupported;
#else
        return supported ? noError : audioFormatNotSupported;
#endif
    }

    if (format.mirrorFormat == captureMirrorFlac)
    {
        if (format.mirrorBitsPerSample != 24 ||
            !FlacFileEncoder::supportsSampleRate(sampleRate))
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

// Creates the WAV of a V2 capture. Both it and the mirror have to be new
// files: anything already at either path, or one path leading to the other, is
// invalidParameter, and what was there stays untouched. The mirror is looked
// for once the WAV exists, so a link, another spelling or another letter case
// of the WAV's own path is found too.
inline PlayerErrors createCaptureWav(const std::string &filePath,
                                     const std::string &mirrorFilePath,
                                     const CaptureFormat &format, FILE **outFile)
{
    errno = 0;
    FILE *file = createStudioFile(filePath, studioFileNew);
    if (file == nullptr)
        return errno == EEXIST ? invalidParameter : fileLoadFailed;
    if (format.mirrorFormat != captureMirrorNone &&
        studioFileExists(mirrorFilePath))
    {
        fclose(file);
        removeStudioFile(filePath);
        return invalidParameter;
    }
    *outFile = file;
    return noError;
}

// Whether an opened input can record what a V2 capture asked for. The callback
// has to deliver the requested rate and channels, because the WAV header is
// written already. miniaudio converts a different hardware rate (a 44.1 kHz
// microphone recorded at 48 kHz), which is intended. It would also copy a mono
// input into both sides of a stereo file, which is not: the input itself needs
// at least the requested channels. More are fine and are mixed down.
inline bool captureDeviceDelivers(const ma_device &device,
                                  unsigned int sampleRate,
                                  unsigned int channels)
{
    const unsigned int inputChannels = device.capture.internalChannels;
    return device.sampleRate == sampleRate &&
           device.capture.channels == channels &&
           (inputChannels == 0 || channels <= inputChannels);
}
