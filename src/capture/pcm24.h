#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// The one float to signed 24-bit rule, shared by the safety WAV, the live
// mirrors and the standalone encoders so they all hold the same samples.
// Decoding divides by the same 2^23, which floats represent exactly.
inline int32_t quantizePcm24(float sample)
{
    if (!std::isfinite(sample))
        return 0;
    const float clamped = std::clamp(sample, -1.0f, 1.0f);
    return static_cast<int32_t>(std::clamp<int64_t>(
        std::llrint(static_cast<double>(clamped) * 8388608.0), -8388608,
        8388607));
}

inline float pcm24ToFloat(int32_t sample)
{
    return static_cast<float>(sample) / 8388608.0f;
}

inline void packPcm24(int32_t sample, uint8_t *bytes)
{
    const auto value = static_cast<uint32_t>(sample);
    bytes[0] = static_cast<uint8_t>(value & 0xff);
    bytes[1] = static_cast<uint8_t>((value >> 8) & 0xff);
    bytes[2] = static_cast<uint8_t>((value >> 16) & 0xff);
}

inline int32_t unpackPcm24(const uint8_t *bytes)
{
    const uint32_t value = static_cast<uint32_t>(bytes[0]) |
                           (static_cast<uint32_t>(bytes[1]) << 8) |
                           (static_cast<uint32_t>(bytes[2]) << 16);
    return static_cast<int32_t>(value ^ 0x800000u) - 0x800000;
}
