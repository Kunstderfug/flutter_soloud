#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include "fork_bindings.h"
#ifndef __EMSCRIPTEN__
#include "peak_reducer.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef NO_XIPH_LIBS
#include <FLAC/stream_decoder.h>
#endif

namespace {
struct Job {
    std::string path;
    uint32_t bps;
    uint32_t sourceBits = 0;
    std::atomic<bool> cancelled{false};
    std::mutex worker;
    FILE *file = nullptr;
    std::unique_ptr<soloud_peaks::Reducer> reducer;
    SoloudPeakInfo info{};
    PlayerErrors failure = noError;
#ifndef NO_XIPH_LIBS
    FLAC__StreamDecoder *decoder = nullptr;
#endif
    Job(const char *p, uint32_t rate) : path(p), bps(rate) {}
    ~Job() {
#ifndef NO_XIPH_LIBS
        if (decoder) FLAC__stream_decoder_delete(decoder);
#endif
        if (file) std::fclose(file);
    }
};
std::mutex registryMutex;
std::unordered_map<uint64_t, std::shared_ptr<Job>> registry;
uint64_t nextId = 1;
#ifdef SOLOUD_PEAK_TESTING
std::atomic<void (*)()> readHook{nullptr};
#endif
std::shared_ptr<Job> find(uint64_t id) {
    std::lock_guard<std::mutex> lock(registryMutex);
    auto it = registry.find(id);
    return it == registry.end() ? nullptr : it->second;
}
#ifndef NO_XIPH_LIBS
FLAC__StreamDecoderReadStatus readFlac(const FLAC__StreamDecoder *, FLAC__byte buffer[],
                                     size_t *bytes, void *context) {
    auto &job = *static_cast<Job *>(context);
#ifdef SOLOUD_PEAK_TESTING
    if (auto hook = readHook.load()) hook();
#endif
    if (job.cancelled.load()) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    *bytes = std::fread(buffer, 1, std::min(*bytes, size_t{65536}), job.file);
    if (job.cancelled.load()) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    if (std::ferror(job.file)) { job.failure = fileLoadFailed; return FLAC__STREAM_DECODER_READ_STATUS_ABORT; }
    return *bytes ? FLAC__STREAM_DECODER_READ_STATUS_CONTINUE : FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
}
void metadataFlac(const FLAC__StreamDecoder *, const FLAC__StreamMetadata *metadata, void *context) {
    auto &job = *static_cast<Job *>(context);
    if (metadata->type != FLAC__METADATA_TYPE_STREAMINFO) return;
    const auto &s = metadata->data.stream_info;
    try {
        if (job.reducer || s.channels < 1 || s.channels > 8 || s.bits_per_sample < 4 ||
            s.bits_per_sample > 32 || s.sample_rate == 0) {
            job.failure = fileLoadFailed;
            return;
        }
        if (s.sample_rate > soloud_peaks::Reducer::maxSampleRate ||
            job.bps > s.sample_rate || s.total_samples > soloud_peaks::Reducer::maxFrames ||
            ((s.total_samples * job.bps + s.sample_rate - 1) / s.sample_rate) > soloud_peaks::Reducer::maxBuckets) {
            job.failure = invalidParameter;
            return;
        }
        // Limits take priority even when the file also has surround channels.
        if (s.channels > 2) { job.failure = audioFormatNotSupported; return; }
        job.reducer = std::make_unique<soloud_peaks::Reducer>(s.sample_rate, job.bps);
        job.info.sampleRate = s.sample_rate; job.info.channels = s.channels;
        job.sourceBits = s.bits_per_sample;
        job.info.totalFrames = s.total_samples;
    } catch (const std::bad_alloc &) { job.failure = outOfMemory; }
      catch (...) { job.failure = fileLoadFailed; }
}
FLAC__StreamDecoderWriteStatus writeFlac(const FLAC__StreamDecoder *, const FLAC__Frame *frame,
                                       const FLAC__int32 *const planes[], void *context) {
    auto &job = *static_cast<Job *>(context);
    if (job.cancelled.load() || job.failure != noError || !job.reducer)
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    try {
        const uint64_t next = job.reducer->frames() + frame->header.blocksize;
        if (next > soloud_peaks::Reducer::maxFrames ||
            ((next * job.bps + job.info.sampleRate - 1) / job.info.sampleRate) > soloud_peaks::Reducer::maxBuckets) {
            job.failure = invalidParameter;
            return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
        }
        if (frame->header.channels != job.info.channels || frame->header.sample_rate != job.info.sampleRate ||
            frame->header.bits_per_sample != job.sourceBits ||
            (job.info.totalFrames && job.reducer->frames() + frame->header.blocksize > job.info.totalFrames))
            throw std::invalid_argument("FLAC frame changed");
        job.reducer->pushPlanarSigned(planes, frame->header.blocksize,
                                     frame->header.channels, frame->header.bits_per_sample);
        return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    } catch (const std::length_error &) {
        job.failure = invalidParameter; return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    } catch (const std::bad_alloc &) {
        job.failure = outOfMemory; return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    } catch (...) { job.failure = fileLoadFailed; return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT; }
}
void errorFlac(const FLAC__StreamDecoder *, FLAC__StreamDecoderErrorStatus, void *context) {
    static_cast<Job *>(context)->failure = fileLoadFailed;
}
PlayerErrors initialize(Job &job) {
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, job.path.c_str(), -1, nullptr, 0);
    if (length <= 0) return invalidParameter;
    std::wstring path(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, job.path.c_str(), -1, path.data(), length);
    job.file = _wfopen(path.c_str(), L"rb");
#else
    job.file = std::fopen(job.path.c_str(), "rb");
#endif
    if (!job.file) return fileNotFound;
    char magic[4];
    if (std::fread(magic, 1, 4, job.file) != 4 || std::memcmp(magic, "fLaC", 4)) return fileLoadFailed;
    std::rewind(job.file);
    job.decoder = FLAC__stream_decoder_new();
    if (!job.decoder) return outOfMemory;
    FLAC__stream_decoder_set_md5_checking(job.decoder, true);
    return FLAC__stream_decoder_init_stream(job.decoder, readFlac, nullptr, nullptr, nullptr, nullptr,
        writeFlac, metadataFlac, errorFlac, &job) == FLAC__STREAM_DECODER_INIT_STATUS_OK ? noError : fileLoadFailed;
}
#endif
}

#ifdef SOLOUD_PEAK_TESTING
void soloudPeakTestSetReadHook(void (*hook)()) { readHook.store(hook); }
#endif

PlayerErrors soloud_peakCreate(const char *path, uint32_t bps, uint64_t *outHandle) {
    if (outHandle) *outHandle = 0;
    if (!path || !*path || !outHandle || bps == 0 || bps > 1000) return invalidParameter;
    try {
        auto job = std::make_shared<Job>(path, bps);
        std::lock_guard<std::mutex> lock(registryMutex);
        if (nextId == 0) return unknownError;
        const auto id = nextId++;
        registry.emplace(id, std::move(job)); *outHandle = id;
        return noError;
    } catch (...) { return outOfMemory; }
}
PlayerErrors soloud_peakStep(uint64_t handle, SoloudPeakInfo *outInfo) {
    if (!outInfo) return invalidParameter;
    *outInfo = {};
    try {
        auto job = find(handle); if (!job) return invalidParameter;
        std::unique_lock<std::mutex> lock(job->worker, std::try_to_lock);
        if (!lock.owns_lock()) return invalidParameter;
        try {
            if (job->cancelled.load()) { job->info.state = 2; *outInfo = job->info; return noError; }
#ifdef NO_XIPH_LIBS
            return notImplemented;
#else
            if (job->failure != noError) return job->failure;
            if (!job->decoder) job->failure = initialize(*job);
            if (job->failure != noError) return job->failure;
            const uint64_t start = job->reducer ? job->reducer->frames() : 0;
            for (unsigned blocks = 0; blocks < 64 && job->info.state == 0 &&
                 (job->reducer ? job->reducer->frames() : 0) - start < 65536; ++blocks) {
                if (job->cancelled.load()) break;
                const bool ok = FLAC__stream_decoder_process_single(job->decoder);
                if (job->cancelled.load()) break;
                if (job->failure != noError) return job->failure;
                if (!ok) return job->failure = fileLoadFailed;
                if (FLAC__stream_decoder_get_state(job->decoder) == FLAC__STREAM_DECODER_END_OF_STREAM) {
                    const bool checked = FLAC__stream_decoder_finish(job->decoder);
                    if (!checked || !job->reducer ||
                        (job->info.totalFrames && job->reducer->frames() != job->info.totalFrames))
                        return job->failure = fileLoadFailed;
                    job->info.totalFrames = job->reducer->frames();
                    job->reducer->finish(); job->info.state = 1;
                }
                // Metadata-only calls yield too, even in files with many blocks.
                if ((!job->reducer || job->reducer->frames() == start) && blocks >= 15) break;
            }
            if (job->cancelled.load()) job->info.state = 2;
            if (job->reducer) {
                job->info.completedFrames = job->reducer->frames();
                job->info.bucketCount = static_cast<uint32_t>(job->reducer->pairs().size() / 2);
            }
            *outInfo = job->info; return noError;
#endif
        // Latch a thrown finish/reducer failure while holding the worker
        // lock, so a later step or copy can never treat partial data as final.
        } catch (const std::length_error &) { return job->failure = invalidParameter; }
          catch (const std::bad_alloc &) { return job->failure = outOfMemory; }
          catch (...) { return job->failure = fileLoadFailed; }
    } catch (const std::bad_alloc &) { return outOfMemory; }
      catch (...) { return fileLoadFailed; }
}
PlayerErrors soloud_peakCopy(uint64_t handle, uint32_t first, uint32_t count, int16_t *pairs) {
    if (!pairs || count == 0) return invalidParameter;
    try {
        auto job = find(handle); if (!job) return invalidParameter;
        std::unique_lock<std::mutex> lock(job->worker, std::try_to_lock);
        // Cancellation stops decoding, but cannot invalidate buckets the
        // worker just finished. In particular it may race step -> copy.
        if (!lock.owns_lock() || !job->reducer || job->failure != noError) return invalidParameter;
        const auto &source = job->reducer->pairs();
        if (static_cast<uint64_t>(first) + count > source.size() / 2) return invalidParameter;
        std::memcpy(pairs, source.data() + static_cast<size_t>(first) * 2, static_cast<size_t>(count) * 4);
        return noError;
    } catch (...) { return unknownError; }
}
PlayerErrors soloud_peakCancel(uint64_t handle) {
    try { auto job = find(handle); if (job) job->cancelled.store(true); return noError; }
    catch (...) { return unknownError; }
}
PlayerErrors soloud_peakClose(uint64_t handle) {
    try {
        std::shared_ptr<Job> retired;
        { std::lock_guard<std::mutex> lock(registryMutex);
          auto it = registry.find(handle);
          if (it == registry.end()) return noError;
          retired = std::move(it->second); registry.erase(it);
        }
        retired->cancelled.store(true); return noError;
    } catch (...) { return unknownError; }
}
#endif
