#include "bindings.h"
#include "fork/fork_bindings.h"
#include "player.h"
#include <atomic>
#include <thread>
#include "soloud_wavstream.h"
#include "native_stream/native_stream_decoder.h"
#include <cassert>
#include <fstream>

struct FailingFile : SoLoud::DiskFile {
    int failures = 0;
    bool seek64(int64_t pos) override {
        if (failures > 0) {
            --failures;
            return false;
        }
        return DiskFile::seek64(pos);
    }
};

static void testSeekDuringDispose() {
    assert(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
    std::atomic<bool> started{false};
    std::thread worker([&] {
        // Even a stale handle must pin the player during the sound lookup.
        while (seekFrame(1, 42) != backendNotInited) started = true;
    });
    while (!started) std::this_thread::yield();
    dispose();
    worker.join();
    assert(seekFrame(1, 42) == backendNotInited);
}

int main(int, char **argv) {
    const std::string root = std::string(argv[1]) + "/";
    std::string audio;
    for (int i = 0; i < 9; ++i) {
        std::string frame(417, 0);
        frame.replace(0, 4, "\xff\xfb\x90\x00", 4);
        if (!i) {
            frame.replace(36, 4, "Xing");
            frame.replace(44, 4, "LAME");
            frame[65] = 0x24;
        }
        audio += frame;
    }
    const auto mp3 = root + "test.mp3";
    std::ofstream(mp3, std::ios::binary) << audio;
    FailingFile file;
    assert(file.open(mp3.c_str()) == SoLoud::SO_NO_ERROR);
    SoLoud::WavStream stream;
    assert(stream.loadFile(&file) == SoLoud::SO_NO_ERROR);
    assert(stream.mSampleCount == 8111);
    SoLoud::WavStreamInstance voice(&stream);
    voice.mBaseSamplerate = 44100;
    assert(voice.seekFrame(1000, nullptr, 0) == SoLoud::SO_NO_ERROR);
    file.failures = 1;
    assert(voice.seek(0, nullptr, 0) == SoLoud::FILE_LOAD_FAILED);
    assert(!voice.hasEnded() && voice.mStreamPosition == 1000.0 / 44100);
    file.failures = 2;
    assert(voice.seekFrame(0, nullptr, 0) == SoLoud::FILE_LOAD_FAILED);
    assert(voice.hasEnded());
#if NATIVE_STREAM_SUPPORTED
    const auto path = root + "embedded.mp4";
    const auto asset = "example/assets/audio/aac_lc_stereo_48000.m4a";
    std::ifstream input(asset, std::ios::binary);
    assert(input);
    std::ofstream(path, std::ios::binary) << input.rdbuf() << std::string("\0\0\0\0free", 8) << audio;
    auto valid = Player::decodeFile(path, false, 44100, 2);
    assert(valid.error == noError && valid.sound->soundType == TYPE_NATIVE_STREAM);
    std::ofstream(path, std::ios::binary) << std::string("\0\0\0\x10" "ftypM4A     ", 16) << audio;
    SoLoud::WavStream falsePositive;
    assert(falsePositive.load(path.c_str()) == SoLoud::SO_NO_ERROR);
    auto corrupt = Player::decodeFile(path, false, 44100, 2);
    assert(corrupt.error != noError && !corrupt.sound->sound);
#endif
    testSeekDuringDispose();
    puts("disk_routing_test: PASS");
}
