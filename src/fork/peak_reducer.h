#pragma once
#include <cstdint>
#include <vector>

namespace soloud_peaks {
enum class SampleFormat { f32, s16, s24, s32 };
// s24 is packed little-endian; the other formats are native-endian.
struct SampleDescriptor { SampleFormat format; uint32_t channels; };

// Source-frame buckets; no averaging across channels. A live producer may
// keep this state across arbitrary input chunks, then flush its final tail.
class Reducer {
public:
    Reducer(uint32_t sampleRate, uint32_t bucketsPerSecond);
    void push(const void *interleaved, uint32_t frames, SampleDescriptor format);
    void pushPlanarSigned(const int32_t *const *planes, uint32_t frames,
                          uint32_t channels, uint32_t significantBits);
    void finish();
    uint64_t frames() const { return mFrames; }
    const std::vector<int16_t> &pairs() const { return mPairs; }
    static constexpr uint64_t maxFrames = uint64_t{1} << 40;
    static constexpr uint64_t maxBuckets = uint64_t{1} << 24;
    static constexpr uint32_t maxSampleRate = 768000;
private:
    template <typename Sample> void reduce(uint32_t frames, uint32_t channels, Sample sample);
    void flush();
    uint32_t mRate, mBps;
    uint64_t mFrames = 0, mBucketStart = 0, mBucketEnd;
    int32_t mLow = 32767, mHigh = -32768;
    bool mFinished = false;
    std::vector<int16_t> mPairs;
};
}
