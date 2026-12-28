// How a capture session starts and what it leaves behind when it cannot, with
// the whole plugin on miniaudio's null backend: the V2 capture exports,
// real files, real threads, no audio device. Built and run by
// run_capture_session_start_test.sh.
#include "../../src/bindings.h"
#include "../../src/capture/studio_file.h"
#include "../../src/fork/fork_bindings.h"
#include "../../src/player.h"
#include "../../src/soloud/src/backend/miniaudio/miniaudio.h"
#include "../support/out_of_memory_allocator.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#else
#include <dirent.h>
#endif

#define CHECK(condition)                                              \
    do                                                                \
    {                                                                 \
        if (!(condition))                                             \
        {                                                             \
            oom::disarm();                                            \
            std::cerr << __FILE__ << ":" << __LINE__                  \
                      << ": failed: " #condition << std::endl;        \
            std::_Exit(1);                                            \
        }                                                             \
    } while (false)

namespace
{
    // The hardware the device claims to have; 0 leaves the null backend's own
    // answer, which is that it does not know.
    unsigned int gHardwareChannels = 0;
    unsigned int gStreamChannels = 0;
    int gDevicesOpened = 0;

    ma_result fakeDeviceInit(ma_context *context,
                             const ma_device_config *config, ma_device *device)
    {
        const ma_result result = ma_device_init(context, config, device);
        if (result == MA_SUCCESS)
        {
            ++gDevicesOpened;
            gStreamChannels = device->capture.internalChannels;
        }
        return result;
    }

    ma_result fakeDeviceGetInfo(ma_device *device, ma_device_type type,
                                ma_device_info *info)
    {
        const ma_result result = ma_device_get_info(device, type, info);
        if (result == MA_SUCCESS && gHardwareChannels != 0)
        {
            info->nativeDataFormatCount = 1;
            info->nativeDataFormats[0].channels = gHardwareChannels;
        }
        return result;
    }

    Player *gPlayer = nullptr;
    bool gVoiceVanishes = false;

    // Called right before a voice prepared for a take is let go: it may have
    // ended by then, and the real setPause() finds nothing to start.
    unsigned int preparedVoice(Player &player, unsigned int handle)
    {
        gPlayer = &player;
        if (gVoiceVanishes)
            CHECK(player.stop(handle) == noError);
        return handle;
    }
}

// The session itself, with only these calls answered by the test. The script
// leaves capture_session.cpp out of the plugin's sources.
#define setPause(handle, pause) \
    setPause(preparedVoice(mPlayer, handle), pause)
#define ma_device_init fakeDeviceInit
#define ma_device_get_info fakeDeviceGetInfo
#include "../../src/capture/capture_session.cpp"
#undef ma_device_init
#undef ma_device_get_info
#undef setPause

// The player's own session, to put a new one in its place. An explicit
// instantiation may name a private member.
std::unique_ptr<CaptureSession> &sessionOf(Player &player);
template <std::unique_ptr<CaptureSession> Player::*Member>
struct SessionAccess
{
    friend std::unique_ptr<CaptureSession> &sessionOf(Player &player)
    {
        return player.*Member;
    }
};
template struct SessionAccess<&Player::mCaptureSession>;

namespace
{
    std::string gDir;
    unsigned int gSound = 0;

    // Made once: a start has to be the only thing allocating while one of its
    // allocations is about to fail.
    std::string gWavPath;
    std::string gMirrorPath;
    const std::string &wavPath() { return gWavPath; }
    const std::string &mirrorPath() { return gMirrorPath; }

    // Whether anything is at the path, a link that leads nowhere included.
    bool exists(const std::string &name)
    {
        struct stat info{};
        return lstat(name.c_str(), &info) == 0;
    }

    void removeTake()
    {
        remove(wavPath().c_str());
        remove(mirrorPath().c_str());
    }

    std::string readFile(const std::string &name)
    {
        std::string bytes;
        FILE *file = fopen(name.c_str(), "rb");
        CHECK(file != nullptr);
        char buffer[4096];
        size_t count = 0;
        while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0)
            bytes.append(buffer, count);
        fclose(file);
        return bytes;
    }

    void writeFile(const std::string &name, const std::string &bytes)
    {
        FILE *file = fopen(name.c_str(), "wb");
        CHECK(file != nullptr);
        CHECK(fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size());
        fclose(file);
    }

    int openFiles()
    {
        int count = 0;
        for (int descriptor = 0; descriptor < 1024; ++descriptor)
            count += fcntl(descriptor, F_GETFD) != -1;
        return count;
    }

    // A device or writer left running shows as a thread that stays.
    int threads()
    {
#if defined(__APPLE__)
        proc_taskinfo info{};
        CHECK(proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &info,
                           sizeof(info)) == sizeof(info));
        return info.pti_threadnum;
#else
        int count = 0;
        DIR *tasks = opendir("/proc/self/task");
        CHECK(tasks != nullptr);
        while (const dirent *entry = readdir(tasks))
            count += entry->d_name[0] != '.';
        closedir(tasks);
        return count;
#endif
    }

    // A joined thread may take a moment to leave the system's count.
    bool threadsBackTo(int expected)
    {
        for (int i = 0; i < 500; ++i)
        {
            if (threads() <= expected)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    struct Request
    {
        bool play = false;
        unsigned int channels = 1;
        unsigned int sampleRate = 48000;
        // A chosen input also lists the devices.
        int deviceId = 0;
        float gainDb = 6.0f;
    };

    PlayerErrors startTake(const Request &request, bool *mirrorOn = nullptr)
    {
        unsigned int rate = 0, channels = 0, format = 0, active = 0, handle = 0;
        uint64_t session = 0, capture = 0, playback = 0;
        char *wavName = const_cast<char *>(wavPath().c_str());
        char *mirrorName = const_cast<char *>(mirrorPath().c_str());
        const PlayerErrors result =
            request.play
                ? startCaptureAndPlayV2(
                      wavName, gSound, 0, request.sampleRate, request.channels,
                      480, 1.0f, 0.0f, 0.1, true, 0.0, request.gainDb,
                      request.deviceId, 24, mirrorName, captureMirrorWavPack,
                      24, 0, &handle, &rate, &channels, &session, &capture,
                      &playback, &format, &active)
                : startCaptureV2(wavName, request.sampleRate, request.channels,
                                 480, request.gainDb, request.deviceId, 24,
                                 mirrorName, captureMirrorWavPack, 24, 0,
                                 &rate, &channels, &session, &capture, &format,
                                 &active);
        if (mirrorOn != nullptr)
            *mirrorOn = active != 0;
        return result;
    }

    void waitForInput()
    {
        for (int i = 0; i < 2000; ++i)
        {
            uint64_t host = 0, session = 0, frame = 0;
            unsigned int rate = 0;
            CHECK(getCaptureClockSnapshot(&host, &session, &rate, &frame) ==
                  noError);
            if (frame > 0)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(false);
    }

    void stopTake(bool mirrorExpected)
    {
        unsigned int rate = 0, channels = 0, format = 0, mirrored = 0;
        unsigned int failed = 0;
        uint64_t frames = 0, mirrorFrames = 0, unused = 0;
        CHECK(stopCapture(&rate, &channels, &frames, &unused, &unused, &unused,
                          &unused, &unused, &format, &mirrored, &mirrorFrames,
                          &unused, &unused, &failed) == noError);
        CHECK(failed == 0);
        CHECK(frames > 0);
        CHECK((mirrored != 0) == mirrorExpected);
        CHECK(exists(wavPath()));
        CHECK(exists(mirrorPath()) == mirrorExpected);
    }

    void checkNothingLeft(int filesBefore, int threadsBefore)
    {
        CHECK(isCaptureRecording() == 0);
        CHECK(!exists(wavPath()));
        CHECK(!exists(mirrorPath()));
        CHECK(openFiles() == filesBefore);
        CHECK(threadsBackTo(threadsBefore));
        CHECK(getActiveVoiceCount() == 0);
    }

    int gFaultError = 0;
    int gFaultAfter = 0;
    int gFilesCreated = 0;

    // Counts the files a start opens, and fails one of them on request.
    int openFault(StudioFileOperation operation)
    {
        if (operation != studioFileOpen)
            return 0;
        if (gFaultError != 0 && gFaultAfter-- == 0)
            return gFaultError;
        ++gFilesCreated;
        return 0;
    }

    // Every allocation of a start fails once, from the first path copy to the
    // playing voice, each time in a session that has never recorded: one that
    // has keeps its buffers and would skip those allocations. The same session
    // then has to record a whole take.
    void testNoMemory(const Request &request)
    {
        removeTake();
        gFaultError = 0;
        // Once before counting: what the engine keeps from now on is its own.
        CHECK(startTake(request) == noError);
        waitForInput();
        CHECK(cancelCapture() == noError);
        stopAll();
        CHECK(gPlayer != nullptr);
        const int filesBefore = openFiles();
        const int threadsBefore = threads();
        int failures = 0, afterWav = 0, afterDevice = 0;
        for (long allocation = 0;; ++allocation)
        {
            CHECK(allocation < 2000);
            gFilesCreated = 0;
            gDevicesOpened = 0;
            sessionOf(*gPlayer) = std::make_unique<CaptureSession>(*gPlayer);
            oom::arm(allocation);
            const PlayerErrors result = startTake(request);
            const bool injected = oom::disarm();
            if (!injected)
            {
                CHECK(result == noError);
                CHECK(cancelCapture() == noError);
                stopAll();
                break;
            }
            ++failures;
            afterWav += gFilesCreated > 0;
            afterDevice += gDevicesOpened > 0 && gFilesCreated == 0;
            if (result != outOfMemory)
                std::cerr << "allocation " << allocation << " gave error "
                          << result << std::endl;
            CHECK(result == outOfMemory);
            checkNothingLeft(filesBefore, threadsBefore);
            bool mirrorOn = false;
            CHECK(startTake(request, &mirrorOn) == noError);
            CHECK(mirrorOn);
            waitForInput();
            stopTake(true);
            stopAll();
            removeTake();
            checkNothingLeft(filesBefore, threadsBefore);
        }
        // Both kinds of failure were really reached.
        CHECK(afterWav > 0);
        CHECK(afterDevice > 0);
        std::cout << "  " << failures << " allocations failed, " << afterWav
                  << " with the WAV made, " << afterDevice
                  << " with only the device open\n";
        checkNothingLeft(filesBefore, threadsBefore);
    }

    void testMirrorFailures(bool play)
    {
        Request request;
        request.play = play;
        const int filesBefore = openFiles();
        const int threadsBefore = threads();
        // Storage: the take goes on in the WAV alone.
        for (const int error : {EACCES, ENOSPC, EIO})
        {
            removeTake();
            gFaultError = error;
            gFaultAfter = 1;
            bool mirrorOn = true;
            CHECK(startTake(request, &mirrorOn) == noError);
            CHECK(!mirrorOn);
            gFaultError = 0;
            waitForInput();
            stopTake(false);
            stopAll();
        }
        removeTake();
        // Anything else ends the start and takes the WAV with it.
        const std::pair<int, PlayerErrors> refused[] = {
            {EEXIST, invalidParameter}, {ENOMEM, outOfMemory}};
        for (const auto &fault : refused)
        {
            gFaultError = fault.first;
            gFaultAfter = 1;
            CHECK(startTake(request) == fault.second);
            gFaultError = 0;
            checkNothingLeft(filesBefore, threadsBefore);
        }
        // WavPack has no header field for a rate this high.
        request.sampleRate = 3000000000u;
        gDevicesOpened = 0;
        CHECK(startTake(request) == audioFormatNotSupported);
        CHECK(gDevicesOpened == 1);
        checkNothingLeft(filesBefore, threadsBefore);
        request.sampleRate = 48000;
        // A file really there stays as it is.
        writeFile(mirrorPath(), "kept");
        CHECK(startTake(request) == invalidParameter);
        CHECK(readFile(mirrorPath()) == "kept");
        CHECK(!exists(wavPath()));
        removeTake();
        CHECK(startTake(request) == noError);
        waitForInput();
        stopTake(true);
        stopAll();
        removeTake();
    }

    // PulseAudio opens the two channels asked for on a mono microphone and
    // says so in the stream; only the device itself tells.
    void testMonoHardware()
    {
        const int filesBefore = openFiles();
        const int threadsBefore = threads();
        for (const int deviceId : {-1, 0})
        {
            for (const bool play : {false, true})
            {
                Request request;
                request.deviceId = deviceId;
                request.play = play;
                request.channels = 2;
                gHardwareChannels = 1;
                gFilesCreated = 0;
                CHECK(startTake(request) == audioFormatNotSupported);
                CHECK(gFilesCreated == 0);
                CHECK(gStreamChannels == 2);
                checkNothingLeft(filesBefore, threadsBefore);
                request.channels = 1;
                CHECK(startTake(request) == noError);
                CHECK(cancelCapture() == noError);
                stopAll();
                // Stereo hardware, and hardware nobody knows.
                request.channels = 2;
                for (const unsigned int hardware : {2u, 0u})
                {
                    gHardwareChannels = hardware;
                    CHECK(startTake(request) == noError);
                    CHECK(cancelCapture() == noError);
                    stopAll();
                }
                checkNothingLeft(filesBefore, threadsBefore);
            }
        }
        gHardwareChannels = 0;
    }

    void moveAway(const std::string &name, const std::string &unrelated)
    {
        CHECK(rename(name.c_str(), (name + ".moved").c_str()) == 0);
        writeFile(name, unrelated);
    }

    int swapFilesThenFail(StudioFileOperation operation)
    {
        if (operation != studioFileOpen || gFaultAfter-- != 0)
            return 0;
        moveAway(wavPath(), "someone's wav");
        return ENOMEM;
    }

    void testReplacedFilesSurvive()
    {
        // A cancelled take.
        removeTake();
        CHECK(startTake(Request{}) == noError);
        waitForInput();
        moveAway(wavPath(), "someone's wav");
        moveAway(mirrorPath(), "someone's mirror");
        CHECK(cancelCapture() == noError);
        CHECK(readFile(wavPath()) == "someone's wav");
        CHECK(readFile(mirrorPath()) == "someone's mirror");
        CHECK(exists(wavPath() + ".moved"));
        CHECK(exists(mirrorPath() + ".moved"));
        // A start that fails once the WAV exists.
        removeTake();
        gFaultAfter = 1;
        studioFileFaultForTesting = swapFilesThenFail;
        CHECK(startTake(Request{}) == outOfMemory);
        studioFileFaultForTesting = openFault;
        CHECK(readFile(wavPath()) == "someone's wav");
        CHECK(!exists(mirrorPath()));
        CHECK(isCaptureRecording() == 0);
        removeTake();
        remove((wavPath() + ".moved").c_str());
        remove((mirrorPath() + ".moved").c_str());
    }

    // The files are deleted from the folder they were made in, wherever it is
    // by now, and one deleted and made anew is not theirs.
    void testMovedFolder()
    {
        const std::string wav = wavPath(), mirror = mirrorPath();
        const std::string folder = gDir + "/folder";
        const std::string moved = gDir + "/folder.moved";
        gWavPath = folder + "/take.wav";
        gMirrorPath = folder + "/take.wv";
        const int filesBefore = openFiles();
        CHECK(mkdir(folder.c_str(), 0755) == 0);
        CHECK(startTake(Request{}) == noError);
        waitForInput();
        CHECK(rename(folder.c_str(), moved.c_str()) == 0);
        CHECK(mkdir(folder.c_str(), 0755) == 0);
        writeFile(wavPath(), "someone's wav");
        writeFile(mirrorPath(), "someone's mirror");
        CHECK(cancelCapture() == noError);
        CHECK(readFile(wavPath()) == "someone's wav");
        CHECK(readFile(mirrorPath()) == "someone's mirror");
        CHECK(rmdir(moved.c_str()) == 0); // Empty, or this fails.
        removeTake();
        CHECK(startTake(Request{}) == noError);
        waitForInput();
        removeTake();
        writeFile(wavPath(), "someone's wav");
        writeFile(mirrorPath(), "someone's mirror");
        CHECK(cancelCapture() == noError);
        CHECK(readFile(wavPath()) == "someone's wav");
        CHECK(readFile(mirrorPath()) == "someone's mirror");
        CHECK(openFiles() == filesBefore);
        removeTake();
        CHECK(rmdir(folder.c_str()) == 0);
        gWavPath = wav;
        gMirrorPath = mirror;
    }

    // A take whose playback cannot start is no take.
    void testVoiceGoneBeforePlayback()
    {
        removeTake();
        Request request;
        request.play = true;
        const int filesBefore = openFiles();
        const int threadsBefore = threads();
        gFilesCreated = 0;
        gVoiceVanishes = true;
        CHECK(startTake(request) == soundHandleNotFound);
        gVoiceVanishes = false;
        CHECK(gFilesCreated == 2);
        checkNothingLeft(filesBefore, threadsBefore);
        CHECK(startTake(request) == noError);
        CHECK(getActiveVoiceCount() == 1);
        waitForInput();
        stopTake(true);
        stopAll();
        removeTake();
    }

    // Two seconds of silence: a generated waveform cannot start at an offset.
    unsigned int loadSound()
    {
        const std::string name = gDir + "/sound.wav";
        FILE *file = fopen(name.c_str(), "wb+");
        CHECK(file != nullptr);
        CHECK(writeCaptureWavHeader(file, 44100, 1, 32));
        const std::vector<float> samples(88200);
        CHECK(fwrite(samples.data(), 4, samples.size(), file) ==
              samples.size());
        CHECK(finalizeCaptureWav(file, samples.size() * 4, samples.size()));
        CHECK(fclose(file) == 0);
        std::string bytes = readFile(name);
        unsigned int hash = 0;
        CHECK(loadMem(const_cast<char *>("sound.wav"),
                      reinterpret_cast<unsigned char *>(&bytes[0]),
                      static_cast<int>(bytes.size()), true, &hash) == noError);
        return hash;
    }

    struct Health
    {
        uint64_t written = 0, overflow = 0, silence = 0;
        unsigned int writerFailed = 7, mirrorActive = 7, mirrorFailed = 7;
    };

    PlayerErrors readHealth(Health *health)
    {
        return getCaptureHealth(&health->written, &health->overflow,
                                &health->silence, &health->writerFailed,
                                &health->mirrorActive, &health->mirrorFailed);
    }

    std::atomic<bool> gMirrorDiskFull{false};

    int mirrorDiskFull(StudioFileOperation operation)
    {
        return gMirrorDiskFull && (operation == studioFileWrite ||
                                   operation == studioFileFlush)
                   ? ENOSPC
                   : 0;
    }

    // getCaptureHealth() while a take records, asked by a thread that is not
    // the session's: a mirror and then a WAV whose disk fills up show at once,
    // not only when the take stops.
    void testLiveHealth()
    {
        removeTake();
        Health health;
        CHECK(readHealth(&health) == invalidParameter);
        CHECK(health.writerFailed == 7); // Nothing is written on an error.

        studioFileFaultForTesting = mirrorDiskFull;
        CHECK(startTake(Request{}) == noError);
        std::atomic<bool> done{false};
        std::atomic<bool> recorded{false}, mirrorGone{false}, writerGone{false};
        std::thread reader([&] {
            uint64_t written = 0;
            while (!done)
            {
                Health now;
                CHECK(readHealth(&now) == noError);
                CHECK(now.written >= written);
                written = now.written;
                CHECK(now.mirrorActive + now.mirrorFailed == 1);
                CHECK(now.mirrorFailed == 1 || !mirrorGone);
                CHECK(now.writerFailed == 1 || !writerGone);
                recorded = written > 0;
                mirrorGone = now.mirrorFailed == 1;
                writerGone = now.writerFailed == 1;
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        });
        const auto waitFor = [](const std::atomic<bool> &seen) {
            for (int i = 0; i < 5000 && !seen; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            CHECK(seen);
        };
        waitFor(recorded);
        CHECK(!mirrorGone);
        CHECK(!writerGone);
        CHECK(readHealth(&health) == noError);
        CHECK(health.writerFailed == 0);
        CHECK(health.mirrorActive == 1);
        CHECK(health.mirrorFailed == 0);

        gMirrorDiskFull = true;
        waitFor(mirrorGone);
        CHECK(!writerGone);

        // No file of this process may grow from here on, as on a full disk.
        rlimit before{};
        CHECK(getrlimit(RLIMIT_FSIZE, &before) == 0);
        rlimit full = before;
        full.rlim_cur = 1;
        signal(SIGXFSZ, SIG_IGN);
        CHECK(setrlimit(RLIMIT_FSIZE, &full) == 0);
        waitFor(writerGone);
        CHECK(setrlimit(RLIMIT_FSIZE, &before) == 0);
        done = true;
        reader.join();
        CHECK(cancelCapture() == noError);
        gMirrorDiskFull = false;
        studioFileFaultForTesting = openFault;
        CHECK(readHealth(&health) == invalidParameter);
        removeTake();

        // The next take starts healthy, also one without a mirror.
        CHECK(startTake(Request{}) == noError);
        CHECK(readHealth(&health) == noError);
        CHECK(health.writerFailed == 0 && health.mirrorActive == 1 &&
              health.mirrorFailed == 0);
        CHECK(cancelCapture() == noError);
        removeTake();
    }

    // Asks for the health all the time, through the export or, with [session],
    // directly. Values of two takes must never be mixed: takes alternate
    // between a healthy one and one whose mirror cannot be written, and only
    // the thread that starts them knows which is running.
    class HealthPoller
    {
    public:
        explicit HealthPoller(const CaptureSession *session = nullptr)
            : mThread([this, session] { poll(session); })
        {
        }
        ~HealthPoller()
        {
            mDone = true;
            mThread.join();
        }
        // Waits until it got this answer again.
        void waitFor(PlayerErrors answer)
        {
            std::atomic<int> &seen = counter(answer);
            const int before = seen;
            for (int i = 0; i < 20000 && seen == before; ++i)
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            CHECK(seen != before);
        }
        // Around a take: which one is running, 0 for none. It may be any while
        // it changes, so [poll] only compares when it stayed the same.
        std::atomic<uint64_t> take{0};
        std::atomic<bool> mirrorBroken{false};

    private:
        std::atomic<int> &counter(PlayerErrors answer)
        {
            CHECK(answer == noError || answer == invalidParameter ||
                  answer == backendNotInited);
            return answer == noError            ? mAnswered
                   : answer == invalidParameter ? mNoTake
                                                : mNoEngine;
        }

        void poll(const CaptureSession *session)
        {
            uint64_t lastTake = 0, lastWritten = 0;
            while (!mDone)
            {
                const uint64_t before = take;
                const bool broken = mirrorBroken;
                Health now;
                PlayerErrors result;
                if (session != nullptr)
                {
                    CaptureHealthInfo info;
                    result = session->healthSnapshot(&info);
                    if (result == noError)
                        now = {info.writtenFrames,     info.overflowFrames,
                               info.silenceFrames,     info.writerFailed,
                               info.mirrorActive,      info.mirrorFailed};
                }
                else
                {
                    result = readHealth(&now);
                }
                std::atomic<int> &seen = counter(result);
                if (result == noError)
                {
                    CHECK(now.writerFailed == 0);
                    CHECK(now.mirrorActive + now.mirrorFailed == 1);
                    if (before != 0 && before == take)
                    {
                        CHECK(broken || now.mirrorFailed == 0);
                        CHECK(before != lastTake || now.written >= lastWritten);
                        lastTake = before;
                        lastWritten = now.written;
                    }
                }
                else
                {
                    CHECK(now.writerFailed == 7);
                }
                ++seen;
            }
        }

        std::atomic<bool> mDone{false};
        std::atomic<int> mAnswered{0}, mNoTake{0}, mNoEngine{0};
        std::thread mThread;
    };

    // Two takes in a row, one stopped and one cancelled, and a failed start,
    // while [pollers] ask.
    void takesWhilePolled(std::vector<HealthPoller *> pollers, uint64_t &take)
    {
        const auto each = [&](auto action) {
            for (HealthPoller *poller : pollers)
                action(*poller);
        };
        for (const bool broken : {true, false})
        {
            removeTake();
            each([&](HealthPoller &poller) { poller.mirrorBroken = broken; });
            gMirrorDiskFull = broken;
            CHECK(startTake(Request{}) == noError);
            ++take;
            each([&](HealthPoller &poller) { poller.take = take; });
            waitForInput();
            each([](HealthPoller &poller) { poller.waitFor(noError); });
            each([](HealthPoller &poller) { poller.take = 0; });
            if (broken)
                CHECK(cancelCapture() == noError);
            else
                stopTake(true);
            each([](HealthPoller &poller) { poller.waitFor(invalidParameter); });
        }
        removeTake();
        // Fails after the take was running: its voice does not exist.
        Request failing;
        failing.play = true;
        const unsigned int sound = gSound;
        gSound = 12345;
        CHECK(startTake(failing) != noError);
        gSound = sound;
        CHECK(isCaptureRecording() == 0);
        removeTake();
    }

    // Asking for the health while takes start, stop, are cancelled and fail to
    // start, and while the engine goes away and comes back.
    void testHealthWhileChanging()
    {
        studioFileFaultForTesting = mirrorDiskFull;
        uint64_t take = 0;
        {
            HealthPoller exported, second;
            HealthPoller direct(sessionOf(*gPlayer).get());
            for (int i = 0; i < 8; ++i)
                takesWhilePolled({&exported, &second, &direct}, take);
        }
        {
            HealthPoller exported, second;
            for (int i = 0; i < 4; ++i)
            {
                // Disposed while a take runs, or without one.
                if ((i & 1) != 0)
                {
                    CHECK(startTake(Request{}) == noError);
                    waitForInput();
                    exported.waitFor(noError);
                }
                dispose();
                exported.waitFor(backendNotInited);
                second.waitFor(backendNotInited);
                removeTake();
                prepareEngineInit(1);
                CHECK(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
                gSound = loadSound();
                exported.waitFor(invalidParameter);
                takesWhilePolled({&exported, &second}, take);
            }
        }
        gMirrorDiskFull = false;
        studioFileFaultForTesting = openFault;
    }

    template <typename Test>
    void run(const char *name, Test test)
    {
        test();
        std::cout << "  ok " << name << std::endl;
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    gDir = argv[1];
    gWavPath = gDir + "/take.wav";
    gMirrorPath = gDir + "/take.wv";
    CHECK(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
    gSound = loadSound();
    studioFileFaultForTesting = openFault;
    run("mono hardware", testMonoHardware);
    run("mirror failures", [] { testMirrorFailures(false); });
    run("mirror failures while playing", [] { testMirrorFailures(true); });
    run("replaced files survive", testReplacedFilesSurvive);
    run("moved folder", testMovedFolder);
    run("voice gone before playback", testVoiceGoneBeforePlayback);
    run("live health", testLiveHealth);
    run("no memory", [] { testNoMemory(Request{}); });
    run("no memory while playing", [] {
        Request request;
        request.play = true;
        testNoMemory(request);
    });
    // Last: it replaces the engine the others work on.
    run("health while takes and engine change", testHealthWhileChanging);
    studioFileFaultForTesting = nullptr;
    dispose();
    std::cout << "capture_session_start_test: PASS" << std::endl;
    return 0;
}
