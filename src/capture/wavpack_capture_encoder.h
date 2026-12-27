#pragma once

#include "studio_file.h"

#include "soloud/src/backend/miniaudio/miniaudio.h"

#include <cstdint>
#include <string>

// A failed prepare leaves no file behind, and one that was there untouched.
StudioCodecResult prepareWavPackCaptureMirror(const std::string &filePath,
                                              unsigned int sampleRate,
                                              unsigned int channels,
                                              unsigned int bitsPerSample,
                                              StudioFileCreation creation,
                                              void **outEncoder);
bool encodeWavPackCaptureMirror(void *encoder, const float *samples,
                                ma_uint32 frameCount);
// The same with signed 24-bit samples, for a 24-bit mirror only.
bool encodeWavPackCaptureMirrorPcm24(void *encoder, const int32_t *samples,
                                     ma_uint32 frameCount);
// Pushes finished blocks to the file.
bool flushWavPackCaptureMirror(void *encoder);
// Both free the encoder. finish() ends the stream and closes the file, or
// deletes it after a failure; discard() always deletes it. Neither deletes
// another file that has taken its place since.
bool finishWavPackCaptureMirror(void *encoder);
void discardWavPackCaptureMirror(void *encoder);
