#pragma once

#include <cstddef>

/// Applies capture gain to a known sample block. Kept independent of devices so
/// the same transform used by the callback can be verified deterministically.
void applyCaptureGain(const float *input, size_t sampleCount, float linearGain,
                      float *output);

/// Peak and RMS of a sample block. Measured after the gain and before any
/// clipping, so a peak above 1.0 shows that the take clips.
void measureCaptureLevel(const float *samples, size_t sampleCount, float *peak,
                         float *rms);
