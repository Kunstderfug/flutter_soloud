#pragma once

#include "soloud/src/backend/miniaudio/miniaudio.h"

#include <cstdint>
#include <string>

bool prepareWavPackCaptureMirror(const std::string &filePath,
                                 unsigned int sampleRate,
                                 unsigned int channels,
                                 unsigned int bitsPerSample,
                                 void **outEncoder);
bool encodeWavPackCaptureMirror(void *encoder, const float *samples,
                                ma_uint32 frameCount);
// The same with signed 24-bit samples, for a 24-bit mirror only.
bool encodeWavPackCaptureMirrorPcm24(void *encoder, const int32_t *samples,
                                     ma_uint32 frameCount);
// Pushes finished blocks to the file.
bool flushWavPackCaptureMirror(void *encoder);
bool finishWavPackCaptureMirror(void *encoder);
