#include "../../src/fork/fork_bindings.h"
#include "../../src/fork/peak_reducer.h"
#include <FLAC/stream_encoder.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using soloud_peaks::Reducer;
using soloud_peaks::SampleFormat;
#ifdef SOLOUD_PEAK_TESTING
void soloudPeakTestSetReadHook(void (*)());
static std::atomic<int> reads{0};
static std::atomic<bool> inMetadata{false}, releaseRead{false};
static void pauseInMetadata() {
    if (++reads == 2) {
        inMetadata.store(true);
        while (!releaseRead.load()) std::this_thread::yield();
    }
}
#endif

static void encode(const fs::path &path, unsigned channels, unsigned bits,
                   const std::vector<int32_t> &samples, unsigned rate = 44100) {
    auto *encoder = FLAC__stream_encoder_new(); assert(encoder);
    assert(FLAC__stream_encoder_set_channels(encoder, channels));
    assert(FLAC__stream_encoder_set_bits_per_sample(encoder, bits));
    assert(FLAC__stream_encoder_set_sample_rate(encoder, rate));
    assert(FLAC__stream_encoder_set_streamable_subset(encoder, false));
    assert(FLAC__stream_encoder_set_total_samples_estimate(encoder, samples.size() / channels));
    assert(FLAC__stream_encoder_init_file(encoder, path.string().c_str(), nullptr, nullptr) == FLAC__STREAM_ENCODER_INIT_STATUS_OK);
    if (!samples.empty())
        assert(FLAC__stream_encoder_process_interleaved(encoder, samples.data(), static_cast<unsigned>(samples.size() / channels)));
    assert(FLAC__stream_encoder_finish(encoder)); FLAC__stream_encoder_delete(encoder);
}

static void reduceTests() {
    // 44.1 kHz/80: bucket boundaries cannot accumulate millisecond drift.
    std::vector<int16_t> pcm(1104, 1); pcm[550] = -32768; pcm[551] = 32767;
    Reducer r(44100, 80);
    r.push(pcm.data(), 550, {SampleFormat::s16, 1});
    r.push(pcm.data() + 550, 554, {SampleFormat::s16, 1}); r.finish();
    assert((r.pairs() == std::vector<int16_t>{-32768, 1, 1, 32767, 1, 1}));
    r.finish(); assert(r.pairs().size() == 6);
    const uint8_t s24[] = {0,0,128,255,255,127,255,255,255,1,0,0};
    Reducer p24(4, 2); p24.push(s24, 4, {SampleFormat::s24, 1}); p24.finish();
    assert((p24.pairs() == std::vector<int16_t>{-32768,32767,-1,0}));
    const int32_t s32[] = {INT32_MIN, INT32_MAX, -1, 65536};
    Reducer p32(4, 2); p32.push(s32, 4, {SampleFormat::s32, 1}); p32.finish();
    assert((p32.pairs() == std::vector<int16_t>{-32768,32767,-1,1}));
    const uint32_t floatBits[] = {0x3e800000, 0x7fc00001, 0x7f800000, 0xff800000};
    float floats[4]; std::memcpy(floats, floatBits, sizeof(floats));
    Reducer pf(4, 2); pf.push(floats, 4, {SampleFormat::f32, 1}); pf.finish();
    assert((pf.pairs() == std::vector<int16_t>{8192,8192,-32768,32767}));
    const int16_t stereo[] = {-32768,32767,-12000,12000};
    Reducer ps(4, 2); ps.push(stereo, 2, {SampleFormat::s16, 2}); ps.finish();
    assert((ps.pairs() == std::vector<int16_t>{-32768,32767}));
    for (unsigned bits : {4u, 8u, 12u, 16u}) {
        const int32_t outside[] = {INT32_MIN, INT32_MAX, -1, 1};
        const int32_t *planes[] = {outside};
        Reducer clipped(4, 2);
        clipped.pushPlanarSigned(planes, 4, 1, bits); clipped.finish();
        assert(clipped.pairs()[0] == -32768 && clipped.pairs()[1] == 32767);
        assert(clipped.pairs()[2] <= clipped.pairs()[3]);
    }
}

static void unknownLength(const fs::path &source, const fs::path &target) {
    std::ifstream in(source, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
    bytes[21] &= static_cast<char>(0xf0);
    std::fill(bytes.begin() + 22, bytes.begin() + 26, 0);
    std::ofstream(target, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

static std::vector<int16_t> read(const fs::path &file, unsigned bps, SoloudPeakInfo &info) {
    uint64_t id = 0; assert(soloud_peakCreate(file.string().c_str(), bps, &id) == noError);
    while (true) {
        const auto status = soloud_peakStep(id, &info);
        if (status != noError) { soloud_peakClose(id); throw status; }
        if (info.state == 1) break;
    }
    std::vector<int16_t> pairs(info.bucketCount * 2);
    if (!pairs.empty()) assert(soloud_peakCopy(id, 0, info.bucketCount, pairs.data()) == noError);
    assert(soloud_peakClose(id) == noError); assert(soloud_peakClose(id) == noError);
    return pairs;
}

int main(int argc, char **argv) {
    if (argc == 3 && std::string(argv[1]) == "--fixtures") {
        const fs::path root = argv[2]; fs::create_directories(root);
        std::vector<int32_t> samples(132301);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<int32_t>(i % 256) - 128;
        encode(root / "pcm8.flac", 1, 8, samples);
        for (auto &sample : samples) sample *= 65536;
        encode(root / "pcm24.flac", 1, 24, samples);
        unknownLength(root / "pcm24.flac", root / "unknown-length.flac");
        encode(root / "empty.flac", 1, 24, {});
        encode(root / "surround.flac", 6, 24, std::vector<int32_t>(6000, 0));
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--bench") {
        const auto start = std::chrono::steady_clock::now();
        uint64_t id = 0; assert(soloud_peakCreate(argv[2], 100, &id) == noError);
        SoloudPeakInfo info{}; double first = -1;
        while (info.state != 1) {
            assert(soloud_peakStep(id, &info) == noError);
            if (info.bucketCount && first < 0) first = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }
        assert(soloud_peakClose(id) == noError);
        const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        assert(soloud_peakCreate(argv[2], 100, &id) == noError);
        assert(soloud_peakStep(id, &info) == noError);
        const auto cancel = std::chrono::steady_clock::now();
        assert(soloud_peakCancel(id) == noError); assert(soloud_peakStep(id, &info) == noError);
        assert(info.state == 2); assert(soloud_peakClose(id) == noError);
        std::cout << "total_s=" << total << " first_s=" << first << " cancel_s="
            << std::chrono::duration<double>(std::chrono::steady_clock::now() - cancel).count() << '\n';
        return 0;
    }
    assert(argc == 2);
    const fs::path root = argv[1]; fs::create_directories(root);
    reduceTests();
    for (unsigned channels : {1u, 2u}) for (unsigned bits : {4u, 8u, 12u, 16u, 24u, 32u}) {
        // A live reducer receives irregular PCM chunks; offline reads encoded
        // FLAC. Their envelopes must be identical, including the last tail.
        std::vector<int32_t> samples(120007 * channels);
        const int shift = static_cast<int>(bits - 4);
        for (size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<int32_t>((static_cast<int64_t>(i % 15) - 7) * (int64_t{1} << shift));
        const auto path = root / ("fixture-" + std::to_string(channels) + "-" + std::to_string(bits) + ".flac");
        encode(path, channels, bits, samples);
        Reducer live(44100, 80);
        uint32_t offset = 0;
        while (offset < 120007) {
            const uint32_t count = std::min(337u, 120007 - offset);
            std::vector<int32_t> a(count), b(count);
            for (uint32_t f = 0; f < count; ++f) {
                a[f] = samples[(offset + f) * channels];
                if (channels == 2) b[f] = samples[(offset + f) * channels + 1];
            }
            const int32_t *planes[] = {a.data(), b.data()};
            live.pushPlanarSigned(planes, count, channels, bits); offset += count;
        }
        live.finish(); SoloudPeakInfo info{};
        assert(read(path, 80, info) == live.pairs()); assert(info.channels == channels);
        assert(info.totalFrames == 120007 && info.completedFrames == 120007);
        auto bytes = std::vector<char>(fs::file_size(path));
        std::ifstream(path, std::ios::binary).read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        const auto truncated = root / "truncated.flac";
        std::ofstream(truncated, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size() - 17));
        bool failed = false;
        try { read(truncated, 80, info); } catch (PlayerErrors e) { failed = e == fileLoadFailed; }
        assert(failed);
        // A valid stream with a wrong stored MD5 must not succeed either.
        bytes[26] ^= 1;
        const auto corrupt = root / "corrupt.flac";
        std::ofstream(corrupt, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        failed = false;
        try { read(corrupt, 80, info); } catch (PlayerErrors e) { failed = e == fileLoadFailed; }
        assert(failed);
    }
    const auto normal = root / "fixture-1-24.flac";
    const auto unknown = root / "unknown.flac";
    unknownLength(normal, unknown);
    SoloudPeakInfo knownInfo{}, unknownInfo{};
    assert(read(unknown, 80, unknownInfo) == read(normal, 80, knownInfo));
    assert(unknownInfo.totalFrames == knownInfo.totalFrames);
    const auto empty = root / "empty.flac";
    encode(empty, 1, 24, {});
    assert(read(empty, 80, unknownInfo).empty()); assert(unknownInfo.totalFrames == 0);
    // STREAMINFO creates a reducer before all metadata has been consumed.
    // A step must still yield after 16 metadata-only process_single calls.
    const auto manyMetadata = root / "many-metadata.flac";
    {
        std::ifstream in(normal, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
        const bool wasLast = (bytes[4] & 0x80) != 0;
        bytes[4] &= 0x7f;
        std::ofstream out(manyMetadata, std::ios::binary);
        out.write(bytes.data(), 42);
        for (int block = 0; block < 100; ++block) {
            const char header[] = {static_cast<char>(wasLast && block == 99 ? 0x81 : 1), 0, 0, 0};
            out.write(header, 4);
        }
        out.write(bytes.data() + 42, static_cast<std::streamsize>(bytes.size() - 42));
    }
    uint64_t metadataToken = 0;
    assert(soloud_peakCreate(manyMetadata.string().c_str(), 100, &metadataToken) == noError);
    assert(soloud_peakStep(metadataToken, &unknownInfo) == noError);
    assert(unknownInfo.state == 0 && unknownInfo.completedFrames == 0);
    assert(soloud_peakClose(metadataToken) == noError);
    assert(read(manyMetadata, 80, unknownInfo) == read(normal, 80, knownInfo));
    uint64_t id = 0; SoloudPeakInfo info{};
    const auto surround = root / "surround.flac";
    encode(surround, 6, 24, std::vector<int32_t>(6000, 0));
    assert(soloud_peakCreate(surround.string().c_str(), 100, &id) == noError);
    assert(soloud_peakStep(id, &info) == audioFormatNotSupported);
    assert(soloud_peakStep(id, &info) == audioFormatNotSupported);
    assert(soloud_peakClose(id) == noError);
    const auto slowRate = root / "slow-rate.flac";
    encode(slowRate, 1, 24, std::vector<int32_t>(100, 0), 50);
    assert(soloud_peakCreate(slowRate.string().c_str(), 100, &id) == noError);
    assert(soloud_peakStep(id, &info) == invalidParameter);
    assert(soloud_peakClose(id) == noError);
    encode(slowRate, 6, 24, std::vector<int32_t>(600, 0), 50);
    assert(soloud_peakCreate(slowRate.string().c_str(), 100, &id) == noError);
    assert(soloud_peakStep(id, &info) == invalidParameter);
    assert(soloud_peakClose(id) == noError);
    // A declared length above the bucket budget is unsupported, not corrupt.
    {
        char header[42]; std::ifstream(normal, std::ios::binary).read(header, 42);
        header[21] |= 0x0f; std::fill(header + 22, header + 26, static_cast<char>(0xff));
        const auto enormous = root / "large.flac";
        std::ofstream(enormous, std::ios::binary).write(header, 42);
        assert(soloud_peakCreate(enormous.string().c_str(), 1000, &id) == noError);
        assert(soloud_peakStep(id, &info) == invalidParameter);
        assert(soloud_peakClose(id) == noError);
    }
    // Force precisely the step -> cancel -> copy interleaving from another
    // thread. Completed buckets remain readable; the next step is cancelled.
    for (int iteration = 0; iteration < 100; ++iteration) {
        assert(soloud_peakCreate(normal.string().c_str(), 100, &id) == noError);
        assert(soloud_peakStep(id, &info) == noError && info.bucketCount > 0);
        std::thread canceller([id] { assert(soloud_peakCancel(id) == noError); });
        canceller.join();
        std::vector<int16_t> pairs(info.bucketCount * 2);
        assert(soloud_peakCopy(id, 0, info.bucketCount, pairs.data()) == noError);
        assert(soloud_peakStep(id, &info) == noError && info.state == 2);
        assert(soloud_peakClose(id) == noError);
    }
    assert(soloud_peakCreate("unused", 0, &id) == invalidParameter);
    assert(soloud_peakStep(0, &info) == invalidParameter);
    assert(soloud_peakCreate("unused", 100, &id) == noError);
    assert(soloud_peakCancel(id) == noError); assert(soloud_peakStep(id, &info) == noError);
    assert(info.state == 2); assert(soloud_peakClose(id) == noError);
    // Large metadata: race cancellation/close against a decoder in read().
    const auto padding = root / "metadata.flac";
    {
        // A real STREAMINFO followed by long padding ensures read #2 is in
        // metadata, rather than an immediate invalid-header refusal.
        char header[42];
        std::ifstream(root / "fixture-1-24.flac", std::ios::binary).read(header, 42);
        header[4] = 0;
        std::ofstream out(padding, std::ios::binary); out.write(header, 42);
        std::vector<char> zero(65536, 0);
        for (int block = 0; block < 16; ++block) {
            const char header[] = {1, 0x7f, static_cast<char>(0xff), static_cast<char>(0xff)};
            out.write(header, 4);
            for (int n = 0; n < 127; ++n) out.write(zero.data(), 65536);
            out.write(zero.data(), 65535);
        }
    }
    for (int iteration = 0; iteration < 20; ++iteration) {
        assert(soloud_peakCreate(padding.string().c_str(), 100, &id) == noError);
        const auto token = id;
#ifdef SOLOUD_PEAK_TESTING
        reads.store(0); inMetadata.store(false); releaseRead.store(false);
        soloudPeakTestSetReadHook(pauseInMetadata);
#endif
        std::thread worker([token] { SoloudPeakInfo state{}; soloud_peakStep(token, &state); });
#ifdef SOLOUD_PEAK_TESTING
        while (!inMetadata.load()) std::this_thread::yield();
#endif
        assert(soloud_peakCancel(id) == noError); assert(soloud_peakClose(id) == noError);
#ifdef SOLOUD_PEAK_TESTING
        releaseRead.store(true);
#endif
        worker.join(); assert(soloud_peakStep(id, &info) == invalidParameter);
    }
#ifdef SOLOUD_PEAK_TESTING
    soloudPeakTestSetReadHook(nullptr);
#endif
    fs::remove_all(root);
    std::cout << "peak_job_test: PASS\n";
}
