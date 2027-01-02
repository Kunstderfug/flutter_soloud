#include "fork/fork_bindings.h"
#include "native_stream/m4a_gapless.h"
#define DR_MP3_NO_STDIO
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_IMPLEMENTATION
#include "soloud/src/audiosource/wav/dr_mp3.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <fstream>
#include <thread>
#include <vector>

using namespace std;
static const auto ui = this_thread::get_id();
static atomic<unsigned> disposed{0};
static unsigned created = 0;
static unsigned refills = 0;

static uint64_t active;
static unsigned cancelPass = 0, cancelAt = 0;
static atomic<bool> reading{false}, resumeRead{false};

void mediaTestRefill() {
    ++refills;
    if (cancelPass == 4 && refills == cancelAt)
        assert(studio_media_decoder_cancel(active) == studioCodecOk);
}
void mediaTestDisposed() {
    assert(this_thread::get_id() != ui);
    ++disposed;
}

void mediaTestStep(unsigned pass, uint64_t index) {
    if (pass == cancelPass && index == cancelAt)
        assert(studio_media_decoder_cancel(active) == studioCodecOk);
    if (pass == 3 && cancelPass == 3) {
        reading = true;
        while (!resumeRead) this_thread::yield();
    }
}

static uint64_t token() {
    assert(studio_media_decoder_create_token(&active) == studioCodecOk);
    ++created;
    return active;
}

static void retire() {
    assert(studio_media_decoder_close(active) == studioCodecOk);
    assert(studio_media_decoder_close(active) == studioCodecOk);
}

static string root;
static StudioMediaInfo info;
static StudioCodecResult openFile(string name, bool table = false, unsigned format = 1) {
    return studio_media_decoder_open_token(token(), (root + name).c_str(), format, 1, table, &info);
}

static vector<float> readBatch(unsigned n, int64_t pos = -1, unsigned expectedSkips = 0) {
    vector<float> out(n * info.channels);
    uint32_t got, skipped;
    assert(studio_media_decoder_read(active, pos, out.data(), n, &got, &skipped) == studioCodecOk);
    assert(skipped == expectedSkips);
    out.resize(got * info.channels);
    return out;
}

// MPEG-1 Layer III, 128 kb/s at 44100 Hz. Zero side information decodes
// silence. An impossible big_values field invalidates a single frame.
static void mp3Fixture(unsigned corrupt, bool tagged = true) {
    string bytes;
    for (unsigned i = 0; i <= 8; ++i) {
        string frame(417, 0);
        frame.replace(0, 4, "\xff\xfb\x90\x00", 4);
        if (!i && tagged) {
            frame.replace(36, 4, "Xing");
            frame.replace(44, 4, "LAME");
            frame[65] = 0x24; // 576 + 529 decoder delay
        }
        if (i == corrupt) frame.replace(4, 32, 32, char(0xff));
        bytes += frame;
    }
    ofstream(root + "fixture.mp3", ios::binary) << bytes;
}

static void testLayer() {
    for (bool table : {false, true}) {
        assert(openFile("tagged.mp2", table) == studioCodecDamagedAudio);
        retire();
    }
}

static void testLeadingDamage() {
    mp3Fixture(0, false);
    for (bool table : {false, true}) {
        assert(openFile("fixture.mp3", table) == studioCodecOk);
        assert(readBatch(32768, -1, 1).size() == 8 * 1152 * 2);
        assert(readBatch(1).empty());
        retire();
    }
}

static void testReservoir() {
    assert(openFile("reservoir.mp3") == studioCodecOk);
    vector<float> reference;
    for (;;) {
        auto batch = readBatch(32768);
        if (batch.empty()) break;
        reference.insert(reference.end(), batch.begin(), batch.end());
    }
    retire();
    assert(openFile("reservoir.mp3", true) == studioCodecOk);
    for (unsigned position : {1254321, 741017, 1100100}) {
        refills = 0;
        auto batch = readBatch(2048, position);
        assert(batch.size() == 4096 && reference.size() >= 2 * position + batch.size());
        assert(equal(batch.begin(), batch.end(), reference.begin() + 2 * position));
        // One 64 KiB refill covers the lead-in and table interval.
        assert(refills == 1);
    }
    retire();
}

static void testSeekCancellation() {
    for (bool table : {false, true}) {
        assert(openFile("reservoir.mp3", table) == studioCodecOk);
        refills = 0;
        cancelPass = 4;
        cancelAt = 1;
        float pcm[2];
        uint32_t got, skips;
        assert(studio_media_decoder_read(active, 1254321, pcm, 1, &got, &skips)
               == studioCodecCancelled);
        assert(refills == 1 && got == 0);
        cancelPass = 0;
        retire();
    }
}

static void testMp3() {
    mp3Fixture(99);
    assert(openFile("fixture.mp3", true) == studioCodecOk);
    assert(info.totalFrames == 8111 && readBatch(32768).size() == 8111 * 2);
    retire();
    for (unsigned bad : {1, 4}) {
        mp3Fixture(bad);
        assert(openFile("fixture.mp3") == studioCodecOk);
        assert(info.totalFrames == 0);
        assert(readBatch(32768, -1, 1).size() == (8111 - 1152) * 2);
        assert(readBatch(10).empty());
        retire();
    }
    for (auto point : {pair{1u, 10u}, pair{2u, 0u}, pair{2u, 50u}}) {
        cancelPass = point.first;
        cancelAt = point.second;
        assert(openFile("tone.mp3", true) == studioCodecCancelled);
        retire();
    }
    cancelPass = 0;
    assert(openFile("tone.mp3") == studioCodecOk);
    const auto reference = readBatch(32768);
    assert(reference.size() == 65536 && info.totalFrames == 132300);
    retire();
    assert(openFile("tone.mp3", true) == studioCodecOk);
    assert(info.totalFrames == 132300);
    auto check = [&](int64_t seek, unsigned start, unsigned n) {
        const auto data = readBatch(n, seek);
        assert(data.size() == 2 * n && equal(data.begin(), data.end(), reference.begin() + 2 * start));
    };
    check(-1, 0, 15053);
    check(15052, 15052, 10);
    check(15000, 15000, 3);
    check(-1, 15003, 90);
    check(28000, 28000, 128);
    check(2000, 2000, 100);
    uint32_t got, skipped;
    float pcm[2];
    assert(studio_media_decoder_read(active, -1, pcm, 32769, &got, &skipped) == studioCodecInvalidArgument);
    cancelPass = 3;
    thread worker([&] {
        assert(studio_media_decoder_read(active, -1, pcm, 1, &got, &skipped) == studioCodecCancelled);
    });
    for (unsigned i = 0; i < 5000 && !reading; ++i)
        this_thread::sleep_for(chrono::milliseconds(1));
    assert(reading);
    studio_media_decoder_cancel(active);
    retire();
    resumeRead = true;
    worker.join();
    assert(studio_media_decoder_read(active, -1, pcm, 1, &got, &skipped) == studioCodecCancelled);
    cancelPass = 0;
}

static string word(uint32_t n) {
    return {char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
}

static string box(string type, string payload = {}) {
    return word(uint32_t(8 + payload.size())) + type + payload;
}

static string track(string kind, string sample, string edits = {}) {
    const string desc = box("stsd", word(0) + word(1) + sample);
    return box("trak", box("mdia", box("hdlr", string(8, 0) + kind) +
        box("mdhd", string(12, 0) + word(44100) + word(44100)) +
        box("minf", box("stbl", desc))) + edits);
}

static void testM4a() {
    const string audio = track("soun", box("mp4a"));
    const string edits = box("edts", box("elst", word(0) + word(2) +
        word(100) + word(3) + word(65536) + word(20) + word(-1) + word(65537)));
    const string moov = box("moov", track("soun", box("mp4a"), edits) + audio +
        track("vide", box("encv")) + box("udta", box("meta", box("covr"))));
    auto parse = [&](string boxes) {
        const auto bytes = box("ftyp", "M4A ") + boxes + box("mdat");
        M4aGaplessInfo g;
        assert(parseM4aGaplessMemory(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), g));
        return g;
    };
    for (auto boxes : {moov + box("moof"), box("moof") + moov}) {
        const auto g = parse(boxes);
        assert(g.audioTrackCount == 2 && g.videoTrackCount == 1 && g.hasProtection && g.isFragmented);
        assert(g.elstEntryCount == 2 && g.hasEmptyEdit && g.hasNonUnityRate && g.editMediaTime == 3);
    }
    assert(parse(box("moov", audio + box("mvex"))).isFragmented);
    assert(parse(box("moov", track("soun", box("enca")))).hasProtection);
    assert(parse(box("moov", track("soun", box("mp4a", string(28, 0) + box("sinf"))))).hasProtection);
    ofstream(root + "adts", ios::binary) << "\xff\xf1\x50\x80\x67\xff\xfc\x01";
#ifdef __APPLE__
    assert(openFile("adts", false, 2) == studioCodecDamagedAudio);
    retire();
    for (const auto *name : {"audio", "video", "mvex", "rate", "empty", "multiple",
                             "protected", "fragment"}) {
        assert(openFile(string(name) + ".m4a", false, 2) == studioCodecDamagedAudio);
        retire();
    }
    assert(openFile("trim.m4a", false, 2) == studioCodecOk);
    assert(info.totalFrames == 22050 && readBatch(32768).size() == 22050 * info.channels);
    retire();
    assert(openFile("tone.m4a", false, 2) == studioCodecOk);
    assert(std::rename((root + "adts").c_str(), (root + "tone.m4a").c_str()) == 0);
    assert(info.totalFrames == 44100 && readBatch(100, 40000).size() == 100 * info.channels);
#else
    assert(openFile("tone.m4a", false, 2) == studioCodecUnsupported);
#endif
    retire();
}

int main(int, char **argv) {
    root = string(argv[1]) + "/";
    token();
    retire();
    testLayer();
    testLeadingDamage();
    testReservoir();
    testSeekCancellation();
    testMp3();
    testM4a();
    for (unsigned i = 0; i < 5000 && disposed != created; ++i)
        this_thread::sleep_for(chrono::milliseconds(1));
    assert(disposed == created);
    puts("studio_media_decoder_test: PASS");
}
