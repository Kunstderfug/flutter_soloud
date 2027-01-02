// File-only Studio decoder. The registry lock never covers decoder work.
#ifndef __EMSCRIPTEN__
#include "fork_bindings.h"
#include "../native_decoder/native_audio_decoder.h"
#include "../native_stream/m4a_gapless.h"
#include "../native_stream/native_stream_decoder.h"
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_NO_STDIO
#include "../soloud/src/audiosource/wav/soloud_mp3_length.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef STUDIO_MEDIA_TEST
extern void mediaTestStep(unsigned pass, uint64_t frame);
extern void mediaTestDisposed();
extern void mediaTestRefill();
#endif

namespace {
using Result = StudioCodecResult;
constexpr unsigned tailCapacity = 64;

struct MediaDecoderEntry {
    std::atomic<bool> cancelled{false};
    std::mutex mutex;
    std::shared_ptr<MediaDecoderEntry> next;
    StudioMediaInfo info{};
    bool attempted = false;
    bool ready = false;
    bool strict = false;
    SoLoud::DiskFile disk;
    drmp3 mp3{};
    bool initialized = false;
    uint32_t initialSkipped = 0;
    std::vector<drmp3_seek_point> points;
    std::unique_ptr<NativeStreamDecoder> apple;
    int fd = -1;
    uint64_t logicalPos = 0, decoderPos = 0;
    unsigned tailFrames = 0;
    std::vector<float> tail;

    ~MediaDecoderEntry() {
        if (initialized) drmp3_uninit(&mp3);
#ifdef __APPLE__
        apple.reset();
        if (fd >= 0) ::close(fd);
#endif
#ifdef STUDIO_MEDIA_TEST
        mediaTestDisposed();
#endif
    }

    bool stopped() const { return cancelled.load(std::memory_order_acquire); }
};
using Entry = std::shared_ptr<MediaDecoderEntry>;

// Intrusive queue: retiring a token needs no allocation. An outstanding
// open/read may retain the last reference on its own worker.
struct Registry {
    std::mutex mutex;
    std::condition_variable wake;
    std::unordered_map<uint64_t, Entry> entries;
    uint64_t serial = 0;
    Entry head;
    MediaDecoderEntry *last = nullptr;
    bool done = false;
    std::thread reaper{[this] {
        for (;;) {
            Entry retired;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [&] { return done || head; });
                if (!head) return;
                retired = std::move(head);
                head = std::move(retired->next);
                if (!head) last = nullptr;
            }
        }
    }};

    ~Registry() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            done = true;
        }
        wake.notify_one();
        reaper.join();
    }
};

Registry &registry() {
    static Registry instance;
    return instance;
}

template<class F>
Result guarded(F run) noexcept {
    try { return run(); }
    catch (const std::bad_alloc &) { return studioCodecResourceLimit; }
    catch (...) { return studioCodecIoError; }
}

template<class F>
Result withEntry(uint64_t token, F run) {
    return guarded([&] {
        auto &r = registry();
        Entry entry;
        {
            std::lock_guard<std::mutex> lock(r.mutex);
            auto it = r.entries.find(token);
            if (it == r.entries.end()) return studioCodecCancelled;
            entry = it->second;
        }
        if (entry->stopped()) return studioCodecCancelled;
        std::lock_guard<std::mutex> lock(entry->mutex);
        if (entry->stopped()) return studioCodecCancelled;
        const auto result = run(*entry);
        return entry->stopped() ? studioCodecCancelled : result;
    });
}

size_t onRead(void *user, void *buffer, size_t bytes) {
    auto &entry = *static_cast<MediaDecoderEntry *>(user);
    if (entry.stopped()) return 0;
#ifdef STUDIO_MEDIA_TEST
    mediaTestRefill();
    if (entry.stopped()) return 0;
#endif
    return entry.disk.read(
        static_cast<unsigned char *>(buffer), unsigned(std::min<size_t>(bytes, UINT_MAX)));
}

drmp3_bool32 onSeek(void *user, int offset, drmp3_seek_origin origin) {
    auto &entry = *static_cast<MediaDecoderEntry *>(user);
    if (entry.stopped()) return 0;
    auto &file = entry.disk;
    const uint64_t base = origin == DRMP3_SEEK_END ? file.length64() :
                          origin == DRMP3_SEEK_CUR ? file.pos64() : 0;
    if (base > INT64_MAX || (offset > 0 && base > uint64_t(INT64_MAX - offset))) return 0;
    const int64_t target = int64_t(base) + offset;
    return target >= 0 && file.seek64(target) && file.pos64() == uint64_t(target);
}

drmp3_bool32 onTell(void *user, drmp3_int64 *cursor) {
    *cursor = static_cast<MediaDecoderEntry *>(user)->disk.pos64();
    return *cursor >= 0;
}

// Probe just the first audio frame for playback. Strict imports check every
// frame. A seek table also needs the full count and a second pass for offsets.
// Allow reservoir warmup before the two decoded frames dr_mp3 needs for synthesis.
constexpr unsigned leadFrames = 12;
Result scan(MediaDecoderEntry &e, unsigned pass, uint64_t interval, uint64_t &pcm) {
    auto &file = e.disk;
    const uint64_t start = e.mp3.streamStartOffset;
    const uint64_t end = std::min<uint64_t>(file.length64(), e.mp3.streamLength);
    if (start >= end || !file.seek64(start)) return studioCodecIoError;
    drmp3dec decoder{};
    drmp3dec_init(&decoder);
    std::array<unsigned char, 65536> buffer;
    size_t at = 0, available = 0;
    uint64_t history[leadFrames]{}, index = 0, cursor = start, target = interval;
    pcm = 0;
    while (cursor < end) {
#ifdef STUDIO_MEDIA_TEST
        mediaTestStep(pass, index);
#endif
        if (e.cancelled.load(std::memory_order_acquire)) return studioCodecCancelled;
        if (available < 16384 && available < end - cursor) {
            std::memmove(buffer.data(), buffer.data() + at, available);
            at = 0;
            const auto n = unsigned(std::min<uint64_t>(buffer.size(), end - cursor) - available);
            if (file.read(buffer.data() + available, n) != n) return studioCodecIoError;
            available += n;
        }
        drmp3dec_frame_info info{};
        const int count = drmp3dec_decode_frame(&decoder, buffer.data() + at,
                                                int(available), nullptr, &info);
        if (info.frame_bytes <= 0 || size_t(info.frame_bytes) > available) break;
        if (info.layer) {
            if (info.layer != 3) return studioCodecDamagedAudio;
            if (pass == 0) return studioCodecOk;
            if (pass == 2 && count > 0 && pcm >= target && index >= leadFrames &&
                e.points.size() < 16384) {
                e.points.push_back({history[index % leadFrames], pcm, leadFrames, 0});
                target += interval;
            }
            history[index++ % leadFrames] = cursor;
            pcm += count;
        }
        at += info.frame_bytes;
        available -= info.frame_bytes;
        cursor += info.frame_bytes;
    }
    return pcm ? studioCodecOk : studioCodecDamagedAudio;
}

Result inspectMp3(MediaDecoderEntry &e, uint64_t known, bool table) {
    uint64_t coded, checked;
    Result r = scan(e, table || e.strict ? 1 : 0, 0, coded);
    if (r != studioCodecOk || !table) return r;
    const auto interval = std::max<uint64_t>(e.mp3.sampleRate / 4, (coded + 16383) / 16384);
    r = scan(e, 2, interval, checked);
    if (r != studioCodecOk) return r;
    if (checked != coded) return studioCodecDamagedAudio;
    if (!e.points.empty() &&
        !drmp3_bind_seek_table(&e.mp3, uint32_t(e.points.size()), e.points.data()))
        return studioCodecDamagedAudio;
    e.info.totalFrames = SoLoud::mp3PlayableFrameCount(e.mp3,
        e.mp3.totalPCMFrameCount == DRMP3_UINT64_MAX ? coded : known);
    return studioCodecOk;
}

// A one-sample request at each compressed boundary exposes skipped frames
// before the next successful decode resets the counter, including at EOF.
uint32_t strictRead(MediaDecoderEntry &e, float *out, uint32_t frames, uint32_t &skipped) {
    auto &m = e.mp3;
    uint32_t done = 0;
    while (done < frames && !e.stopped()) {
        const unsigned step = m.pcmFramesRemainingInMP3Frame ?
            std::min(frames - done, m.pcmFramesRemainingInMP3Frame) : 1;
        m.mp3FramesSkipped = 0;
        const auto got = drmp3_read_pcm_frames_f32(&m, step, out ? out + done * m.channels : nullptr);
        skipped += m.mp3FramesSkipped;
        if (!got) break;
        done += uint32_t(got);
    }
    return done;
}

Result openMp3(MediaDecoderEntry &e, const char *path, bool table) {
    if (e.disk.open(path) != SoLoud::SO_NO_ERROR) return studioCodecIoError;
    unsigned char header[64];
    const auto n = e.disk.read(header, sizeof(header));
    if (n < 4 || NativeAudioDecoder::isM4aOrMp4(header, n) ||
        (std::memcmp(header, "ID3", 3) &&
         !(header[0] == 0xff && (header[1] & 0xe6) == 0xe2))) return studioCodecDamagedAudio;
    auto &m = e.mp3;
    if (!e.disk.seek64(0) || !drmp3_init(&m, onRead, onSeek, onTell, nullptr, &e, nullptr))
        return studioCodecDamagedAudio;
    e.initialized = true;
    e.initialSkipped = m.mp3FramesSkipped;
    SoLoud::limitMp3ToAudio(m, &e.disk);
    const uint64_t known = m.totalPCMFrameCount == DRMP3_UINT64_MAX ? 0 : drmp3_get_pcm_frame_count(&m);
    e.info = {1, m.sampleRate, m.channels, known};
    // Header scans use the same file but leave dr_mp3's initial PCM and
    // read-ahead intact. Rewinding the decoder would count leading damage twice.
    const auto resume = e.disk.pos64();
    const auto result = inspectMp3(e, known, table);
    if (result != studioCodecOk) return result;
    if (!e.disk.seek64(resume)) return studioCodecIoError;
    if (e.strict && m.delayInPCMFrames) {
        const auto delay = m.delayInPCMFrames;
        m.delayInPCMFrames = 0;
        const auto got = strictRead(e, nullptr, delay, e.initialSkipped);
        m.delayInPCMFrames = delay;
        if (got != delay && !e.initialSkipped) return studioCodecDamagedAudio;
    }
    return studioCodecOk;
}

#ifdef __APPLE__
bool allowedCodec(uint32_t id) {
    switch (id) {
        case kAudioFormatMPEG4AAC:
        case kAudioFormatMPEG4AAC_HE:
        case kAudioFormatMPEG4AAC_HE_V2:
        case kAudioFormatMPEG4AAC_LD:
        case kAudioFormatMPEG4AAC_ELD:
        case kAudioFormatAppleLossless:
        case kAudioFormatLinearPCM: return true;
        default: return false;
    }
}

Result openM4a(MediaDecoderEntry &e, const char *path) {
    e.fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (e.fd < 0) return studioCodecIoError;
    unsigned char header[8];
    if (pread(e.fd, header, sizeof(header), 0) != sizeof(header) ||
        !NativeAudioDecoder::isM4aOrMp4(header, sizeof(header))) return studioCodecDamagedAudio;
    M4aGaplessInfo g;
    const bool parsed = parseM4aGaplessFd(e.fd, g);
    if (e.strict && (!parsed || g.audioTrackCount != 1 || g.videoTrackCount ||
        g.hasProtection || g.isFragmented || g.elstEntryCount > 1 ||
        g.hasEmptyEdit || g.hasNonUnityRate)) return studioCodecDamagedAudio;
    if (e.stopped()) return studioCodecCancelled;
    std::string error;
    e.apple = openPlatformNativeStreamDecoder(NativeStreamFile{path, e.fd}, error);
    if (!e.apple) return studioCodecDamagedAudio;
    const auto &f = e.apple->format();
    if (e.strict && !allowedCodec(f.formatId)) return studioCodecUnsupported;
    e.info = {2, uint32_t(f.sampleRate), f.channels, f.totalFrames};
    return studioCodecOk;
}
#else
Result openM4a(MediaDecoderEntry &, const char *) { return studioCodecUnsupported; }
#endif

Result readFrames(MediaDecoderEntry &e, int64_t seek, float *out, uint32_t frames,
                  uint32_t &written, uint32_t &skipped) {
    const unsigned channels = e.info.channels;
    if (!e.ready || !channels || !frames || frames > 262144 / sizeof(float) / channels ||
        seek < -1 || !out) return studioCodecInvalidArgument;
#ifdef STUDIO_MEDIA_TEST
    mediaTestStep(3, e.decoderPos);
#endif
    if (seek >= 0) {
        const uint64_t target = seek;
        if (target < e.decoderPos - e.tailFrames || target > e.decoderPos) {
            if (e.info.totalFrames && target > e.info.totalFrames) return studioCodecInvalidArgument;
            if (!(e.apple ? e.apple->seek(target) : drmp3_seek_to_pcm_frame(&e.mp3, target))) {
                e.ready = false; // A failed seek leaves the codec position unknown.
                return studioCodecDamagedAudio;
            }
            e.tailFrames = 0;
            e.decoderPos = target;
        }
        e.logicalPos = target;
    }
    skipped = e.initialSkipped;
    e.initialSkipped = 0;
    while (written < frames && e.logicalPos < e.decoderPos) {
        const auto slot = e.logicalPos++ % tailCapacity;
        std::copy_n(e.tail.data() + slot * channels, channels, out + written++ * channels);
    }
    if (written == frames) return studioCodecOk;
    float *fresh = out + written * channels;
    const unsigned remaining = frames - written;
    const long got = e.apple ? e.apple->read(fresh, remaining) :
        e.strict ? long(strictRead(e, fresh, remaining, skipped)) :
                   long(drmp3_read_pcm_frames_f32(&e.mp3, remaining, fresh));
    if (got < 0 || (e.initialized && std::ferror(e.disk.getFilePtr()))) return studioCodecIoError;
    const unsigned count = unsigned(got);
    for (unsigned i = count > tailCapacity ? count - tailCapacity : 0; i < count; ++i) {
        const auto slot = (e.decoderPos + i) % tailCapacity;
        std::copy_n(fresh + i * channels, channels, e.tail.data() + slot * channels);
    }
    e.tailFrames = std::min(tailCapacity, e.tailFrames + count);
    e.decoderPos += count;
    e.logicalPos = e.decoderPos;
    written += count;
    return studioCodecOk;
}
} // namespace

extern "C" {
Result studio_media_decoder_create_token(uint64_t *out) {
    if (!out) return studioCodecInvalidArgument;
    *out = 0;
    return guarded([&] {
        auto &r = registry();
        auto entry = std::make_shared<MediaDecoderEntry>();
        std::lock_guard<std::mutex> lock(r.mutex);
        r.entries.emplace(++r.serial, std::move(entry));
        *out = r.serial;
        return studioCodecOk;
    });
}

Result studio_media_decoder_cancel(uint64_t token) {
    return guarded([&] {
        auto &r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        auto it = r.entries.find(token);
        if (it != r.entries.end()) it->second->cancelled.store(true, std::memory_order_release);
        return studioCodecOk;
    });
}

Result studio_media_decoder_close(uint64_t token) {
    return guarded([&] {
        auto &r = registry();
        {
            std::lock_guard<std::mutex> lock(r.mutex);
            auto it = r.entries.find(token);
            if (it == r.entries.end()) return studioCodecOk;
            Entry entry = std::move(it->second);
            r.entries.erase(it);
            entry->cancelled.store(true, std::memory_order_release);
            auto &link = r.last ? r.last->next : r.head;
            link = std::move(entry);
            r.last = link.get();
        }
        r.wake.notify_one();
        return studioCodecOk;
    });
}

Result studio_media_decoder_open_token(uint64_t token, const char *path, uint32_t format,
                                       uint32_t strict, uint32_t table, StudioMediaInfo *out) {
    if (!out) return studioCodecInvalidArgument;
    *out = {};
    return withEntry(token, [&](MediaDecoderEntry &e) {
        if (!path || !*path || e.attempted || (format != 1 && format != 2) ||
            strict > 1 || table > 1) return studioCodecInvalidArgument;
        e.attempted = true;
        e.strict = strict;
        const auto result = format == 1 ? openMp3(e, path, table) : openM4a(e, path);
        if (result != studioCodecOk) return result;
        e.tail.resize(tailCapacity * e.info.channels);
        e.ready = true;
        *out = e.info;
        return studioCodecOk;
    });
}

Result studio_media_decoder_info(uint64_t token, StudioMediaInfo *out) {
    if (!out) return studioCodecInvalidArgument;
    return withEntry(token, [&](MediaDecoderEntry &e) {
        if (!e.ready) return studioCodecInvalidArgument;
        *out = e.info;
        return studioCodecOk;
    });
}

Result studio_media_decoder_read(uint64_t token, int64_t seek, float *out, uint32_t frames,
                                 uint32_t *written, uint32_t *skipped) {
    if (!written || !skipped) return studioCodecInvalidArgument;
    *written = *skipped = 0;
    return withEntry(token, [&](MediaDecoderEntry &e) {
        return readFrames(e, seek, out, frames, *written, *skipped);
    });
}
}
#endif
