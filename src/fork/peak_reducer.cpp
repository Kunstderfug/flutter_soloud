#include "peak_reducer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace soloud_peaks {
namespace {
int32_t signedToS16(int32_t sample, uint32_t bits) {
    int64_t scaled;
    if (bits < 16) {
        scaled = static_cast<int64_t>(sample) * (int64_t{1} << (16 - bits));
    } else {
        const int64_t divisor = int64_t{1} << (bits - 16);
        // Floor negative values too, matching Dart's arithmetic shift.
        scaled = sample >= 0 ? sample / divisor :
            -((-static_cast<int64_t>(sample) + divisor - 1) / divisor);
    }
    return static_cast<int32_t>(std::clamp(scaled, int64_t{-32768}, int64_t{32767}));
}
int32_t floatToS16(float sample) {
    // /fp:fast and -ffast-math may assume floats are never NaN or infinity.
    // Classify their bits before doing any floating-point arithmetic.
    uint32_t bits; std::memcpy(&bits, &sample, sizeof(bits));
    const auto magnitude = bits & 0x7fffffff;
    if (magnitude > 0x7f800000) return INT32_MAX;
    if (magnitude == 0x7f800000) return bits >> 31 ? -32768 : 32767;
    const double clamped = std::clamp(static_cast<double>(sample), -1.0, 1.0);
    return static_cast<int32_t>(std::min(32767.0, std::round(clamped * 32768.0)));
}
}
Reducer::Reducer(uint32_t sampleRate, uint32_t bucketsPerSecond)
    : mRate(sampleRate), mBps(bucketsPerSecond), mBucketEnd(0) {
    if (mRate == 0 || mRate > maxSampleRate || mBps == 0 || mBps > 1000 || mBps > mRate)
        throw std::invalid_argument("invalid bucket rate");
    mBucketEnd = mRate / mBps;
}
void Reducer::flush() {
    if (mPairs.size() / 2 >= maxBuckets) throw std::length_error("too many buckets");
    mPairs.push_back(static_cast<int16_t>(mHigh < mLow ? 0 : mLow));
    mPairs.push_back(static_cast<int16_t>(mHigh < mLow ? 0 : mHigh));
    mBucketStart = mFrames;
    mBucketEnd = ((mPairs.size() / 2 + 1) * static_cast<uint64_t>(mRate)) / mBps;
    mLow = 32767; mHigh = -32768;
}
template <typename Sample>
void Reducer::reduce(uint32_t frames, uint32_t channels, Sample sample) {
    if (mFinished || channels == 0 || channels > 2 || mFrames + frames > maxFrames)
        throw std::invalid_argument("invalid PCM dimensions");
    for (uint32_t f = 0; f < frames; ++f) {
        for (uint32_t c = 0; c < channels; ++c) {
            const int32_t value = sample(f, c);
            if (value == INT32_MAX) continue; // NaN, matching the Dart reference.
            mLow = std::min(mLow, value); mHigh = std::max(mHigh, value);
        }
        if (++mFrames == mBucketEnd) flush();
    }
}
void Reducer::push(const void *data, uint32_t frames, SampleDescriptor descriptor) {
    if (!data) throw std::invalid_argument("null PCM");
    const auto *bytes = static_cast<const uint8_t *>(data);
    reduce(frames, descriptor.channels, [&](uint32_t frame, uint32_t channel) {
        const size_t index = static_cast<size_t>(frame) * descriptor.channels + channel;
        switch (descriptor.format) {
        case SampleFormat::f32: {
            float value; std::memcpy(&value, bytes + index * 4, 4); return floatToS16(value);
        }
        case SampleFormat::s16: {
            int16_t value; std::memcpy(&value, bytes + index * 2, 2); return static_cast<int32_t>(value);
        }
        case SampleFormat::s24: {
            const auto *p = bytes + index * 3;
            const uint32_t raw = p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16);
            return signedToS16(static_cast<int32_t>(raw ^ 0x800000) - 0x800000, 24);
        }
        case SampleFormat::s32: {
            int32_t value; std::memcpy(&value, bytes + index * 4, 4); return signedToS16(value, 32);
        }
        }
        throw std::invalid_argument("invalid sample format");
    });
}
void Reducer::pushPlanarSigned(const int32_t *const *planes, uint32_t frames,
                              uint32_t channels, uint32_t bits) {
    if (!planes || channels < 1 || channels > 2 || bits < 4 || bits > 32)
        throw std::invalid_argument("invalid integer PCM");
    for (uint32_t c = 0; c < channels; ++c)
        if (!planes[c]) throw std::invalid_argument("null channel");
    reduce(frames, channels, [&](uint32_t f, uint32_t c) { return signedToS16(planes[c][f], bits); });
}
void Reducer::finish() {
    if (mFinished) return;
    if (mFrames != mBucketStart) flush();
    mFinished = true;
}
}
