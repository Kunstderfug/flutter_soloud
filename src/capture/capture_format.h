#pragma once

#include "capture_mirror.h"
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

// Whether nothing is in the way of a V2 capture's files yet, to refuse it before
// the microphone opens. What really protects them is how they are created.
inline bool captureFilesAreNew(const std::string &filePath,
                               const std::string &mirrorFilePath,
                               const CaptureFormat &format)
{
    return !studioFileExists(filePath) &&
           (format.mirrorFormat == captureMirrorNone ||
            !studioFileExists(mirrorFilePath));
}

// Creates the WAV of a V2 capture. Both it and the mirror have to be new
// files: anything already at either path, or one path leading to the other, is
// invalidParameter, and what was there stays untouched. The mirror is looked
// for once the WAV exists, so a link, another spelling or another letter case
// of the WAV's own path is found too. [outFile] and [outPin] are set as
// soon as the WAV exists, so the caller can clean up whatever happens next.
inline PlayerErrors createCaptureWav(const std::string &filePath,
                                     const std::string &mirrorFilePath,
                                     const CaptureFormat &format,
                                     FILE **outFile,
                                     StudioFilePin *outPin)
{
    errno = 0;
    *outFile = createStudioFile(filePath, studioFileNew, outPin);
    if (*outFile == nullptr)
        return errno == EEXIST ? invalidParameter : fileLoadFailed;
    if (format.mirrorFormat != captureMirrorNone &&
        studioFileExists(mirrorFilePath))
    {
        fclose(*outFile);
        *outFile = nullptr;
        outPin->remove();
        return invalidParameter;
    }
    return noError;
}

// What a V2 capture returns when its mirror cannot start, or noError when it
// records the WAV alone. Only storage problems are worth going on without the
// mirror: the take is then still safe in the WAV.
inline PlayerErrors strictMirrorError(CaptureMirrorStatus status)
{
    switch (status)
    {
    case captureMirrorOk:
    case captureMirrorStorageFailed:
        return noError;
    case captureMirrorFileExists:
        return invalidParameter;
    case captureMirrorOutOfMemory:
        return outOfMemory;
    default:
        return audioFormatNotSupported;
    }
}

// The input channels the hardware behind an opened device has, limited to 2; 0
// when the system does not say. Asks about the device itself, the default one
// included, because some backends (PulseAudio) only repeat the requested count
// in device.capture.internalChannels.
inline unsigned int captureHardwareChannels(ma_device *device)
{
    ma_device_info info;
    return ma_device_get_info(device, ma_device_type_capture, &info) ==
                   MA_SUCCESS
               ? captureNativeChannels(info)
               : 0;
}

// Whether an opened input can record what a V2 capture asked for. The callback
// has to deliver the requested rate and channels, because the WAV and
// its mirror are made for exactly those. The system converts a different hardware rate (a 44.1 kHz
// microphone recorded at 48 kHz), which is intended. It would also copy a mono
// input into both sides of a stereo file, which is not: the input itself needs
// at least the requested channels. More are fine and are mixed down. Neither
// the opened stream nor [hardwareChannels] may be known to have fewer.
inline bool captureDeviceDelivers(const ma_device &device,
                                  unsigned int sampleRate,
                                  unsigned int channels,
                                  unsigned int hardwareChannels)
{
    const unsigned int streamChannels = device.capture.internalChannels;
    return device.sampleRate == sampleRate &&
           device.capture.channels == channels &&
           (streamChannels == 0 || channels <= streamChannels) &&
           (hardwareChannels == 0 || channels <= hardwareChannels);
}

inline unsigned int captureHardwareChannelsV3(ma_device *device)
{
    ma_device_info info{};
    return ma_device_get_info(device, ma_device_type_capture, &info) == MA_SUCCESS
               ? captureNativeChannelsUnclamped(info) : 0;
}

inline bool widthCovers(unsigned int width, unsigned int ch, unsigned int off)
{
    return width >= ch && off <= width - ch;
}

inline bool validCaptureRoute(unsigned int channels, int offset)
{
    return (channels == 1 || channels == 2) &&
           (offset == -1 ||
            (offset >= 0 && offset < static_cast<int>(kStudioMaxInputChannels) &&
             widthCovers(kStudioMaxInputChannels, channels, offset) &&
             (channels == 1 || (offset & 1) == 0)));
}

inline bool captureDeviceDeliversRouted(const ma_device &device,
                                        unsigned int sampleRate,
                                        unsigned int channels,
                                        unsigned int hardwareChannels,
                                        int offset)
{
    const unsigned int internal = device.capture.internalChannels;
    return offset >= 0 && validCaptureRoute(channels, offset) &&
           device.sampleRate == sampleRate &&
           widthCovers(device.capture.channels, channels, offset) &&
           (!internal || widthCovers(internal, channels, offset)) &&
           (!hardwareChannels || widthCovers(hardwareChannels, channels, offset));
}
