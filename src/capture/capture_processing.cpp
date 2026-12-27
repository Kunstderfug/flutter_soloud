#include "capture_processing.h"

#include <algorithm>
#include <cmath>

void applyCaptureGain(const float *input, size_t sampleCount, float linearGain,
                      float *output)
{
    if (input == nullptr || output == nullptr)
        return;
    for (size_t i = 0; i < sampleCount; ++i)
        output[i] = input[i] * linearGain;
}

void measureCaptureLevel(const float *samples, size_t sampleCount, float *peak,
                         float *rms)
{
    float highest = 0.0f;
    double sumSquares = 0.0;
    for (size_t i = 0; i < sampleCount; ++i)
    {
        highest = std::max(highest, std::fabs(samples[i]));
        sumSquares += static_cast<double>(samples[i]) * samples[i];
    }
    *peak = highest;
    *rms = sampleCount == 0
               ? 0.0f
               : static_cast<float>(std::sqrt(
                     sumSquares / static_cast<double>(sampleCount)));
}
