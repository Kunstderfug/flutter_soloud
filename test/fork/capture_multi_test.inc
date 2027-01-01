// Uses the deterministic input backend of capture_channel_routing_test.cpp.
struct WriteIndex {};
auto readMember(WriteIndex);
template struct Access<WriteIndex, &CaptureMonitor::sWrite>;
struct Lanes {};
struct MixBuffer {};
auto readMember(Lanes);
auto readMember(MixBuffer);
template struct Access<Lanes, &CaptureSession::mLaneSlots>;
template struct Access<MixBuffer, &CaptureSession::mMonitorBuffer>;

static void multiExports(const std::string &path, const std::string &uid)
{
    prepareEngineInit(1);
    assert(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
    const std::string second = path + ".other";
    const char *paths[] = {path.c_str(), second.c_str()};
    const unsigned channels[] = {1, 2};
    const int offsets[] = {0, 2};
    const float gains[] = {0, 0};
    unsigned rate, n = 99, stopped, ch[2], formats[2], active[2], failed[2];
    uint64_t origin, start, first, index, end, frames, files[2], mirrors[2], overflow[2], silence[2];
    float peak[2], rms[2], interval[2], held[2];
    auto record = [&] {
        return startCaptureMultiV4(48000, 512, 0, uid.c_str(), 32, 0, 0, 0, 2,
            paths, nullptr, channels, offsets, gains, &rate, &origin, &start, ch, formats, active);
    };
    auto stop = [&](unsigned capacity, uint64_t *counts) {
        return stopCaptureMultiV4(capacity, &rate, &frames, &origin, &start, &first,
            &index, &end, &n, ch, counts, formats, active, mirrors, overflow, silence, failed);
    };
    auto pause = [&](unsigned capacity, uint64_t *counts) {
        return pauseCaptureMultiV4(capacity, &end, &frames, &stopped, &n, counts, mirrors,
                                    overflow, silence, failed, active);
    };
    auto levels = [&](unsigned capacity, float *peaks) {
        return getCaptureLevelSnapshotsMultiV4(capacity, &frames, &n, peaks, rms, interval, held);
    };
    auto health = [&](unsigned capacity, uint64_t *counts) {
        return getCaptureHealthMultiV4(capacity, &n, counts, overflow, silence, failed, active, formats);
    };
    assert(!inputs[0].isDefault && !inputs[1].isDefault);
    const auto beforeDefault = opens;
    assert(startCaptureMultiV4(48000, 512, -1, "", 32, 0, 0, 0, 2, paths, nullptr,
        channels, offsets, gains, &rate, &origin, &start, ch, formats, active) == noError);
    assert(usedDefaultInput && cancelCapture() == noError);
    assert(startCaptureListenMultiV4(48000, 512, -1, nullptr, 2, channels,
        offsets, gains, &rate, &origin, &start, ch) == noError);
    assert(usedDefaultInput && cancelCapture() == noError);
    assert(startCaptureListenMultiV4(48000, 512, -1, "missing", 2, channels,
        offsets, gains, &rate, &origin, &start, ch) == captureDeviceNotFound);
    assert(opens == beforeDefault + 2);
    immediate = true;
    assert(record() == noError);
    assert(!usedDefaultInput);
    immediate = false;
    assert(isCaptureRecording());
    {
        CaptureMonitor::OutputReplacement replacing;
        CaptureMonitor::adoptOutput({1, 2, true, 48000, 512});
    }
    const auto generation = CaptureMonitor::state().generation;
    assert(setCaptureMonitor(1, 1, generation) == noError);
    const float quiet[4]{};
    opened->onData(opened, nullptr, quiet, 1);
    assert(stop(1, files) == invalidParameter && stop(2, mirrors + 1) == invalidParameter);
    assert(stop(2, nullptr) == nullPointer);
    assert(pause(1, files) == captureControlInvalidParameter &&
           pause(2, mirrors) == captureControlInvalidParameter &&
           pause(2, nullptr) == captureControlNullPointer);
    assert(levels(1, peak) == invalidParameter && levels(2, rms) == invalidParameter);
    assert(levels(2, nullptr) == nullPointer);
    assert(health(1, files) == invalidParameter && health(2, overflow) == invalidParameter);
    assert(health(2, nullptr) == nullPointer && n == 99);
    assert(getCaptureLevelSnapshot(peak, rms, interval, held, &frames) == invalidParameter);
    assert(getCaptureHealth(files, overflow, silence, failed, active, formats) == invalidParameter);
    assert(pauseCapture(&end, &frames, files, mirrors, overflow, silence, failed,
                        active, &stopped) == captureControlInvalidParameter);
    assert(stopCapture(&rate, ch, &frames, &origin, &start, &first, &index, &end,
                       formats, active, mirrors, overflow, silence, failed) == invalidParameter);
    assert(levels(2, peak) == noError && n == 2 && frames == 2);
    assert(peak[0] == 0 && interval[0] == .25f && interval[1] == .75f);
    assert(pause(2, files) == captureControlOk && files[0] == 2 && files[1] == 2);
    assert(health(2, files) == noError && files[0] == 2 && files[1] == 2);
    assert(stop(2, files) == noError && frames == 2 && n == 2 && files[1] == 2);
    for (auto file : paths)
        assert(!remove(file));

    std::atomic<bool> done{false};
    std::atomic<unsigned> reads{0};
    std::thread poll([&] {
        while (!done.load())
        {
            unsigned count = 0, error[2], enabled[2], broken[2];
            uint64_t written[2], dropped[2], zeros[2];
            const auto status = getCaptureHealthMultiV4(2, &count, written, dropped,
                                                         zeros, error, enabled, broken);
            if (status == noError)
            {
                assert(count == 2 && written[0] == 0 && written[1] == 0);
                ++reads;
            }
            else
                assert(count == 0);
        }
    });
    for (unsigned i = 0; i < 40; ++i)
    {
        assert(startCaptureListenMultiV4(48000, 512, 0, uid.c_str(), 2, channels,
            offsets, gains, &rate, &origin, &start, ch) == noError);
        opened->onData(opened, nullptr, firstBlock, 1);
        if (i == 0)
            while (!reads.load())
                std::this_thread::yield();
        if (i % 5 == 0)
        {
            dispose();
            prepareEngineInit(1);
            assert(initEngine(-1, 44100, 1024, 2, 0, 0, 0) == noError);
        }
        else
            assert(stop(2, files) == noError && frames == 1 && files[0] == 1 && files[1] == 1);
    }
    done.store(true);
    poll.join();
    dispose();
}

static void multiTests(CaptureSession &session, Player &player,
                       const std::string &path, const std::string &uid)
{
    player.mInited = true;
    CaptureFormat format;
    format.expectedDeviceUid = uid.c_str();
    CaptureLaneConfig lanes[16];
    CaptureStartInfo started[16]{};
    auto &slots = session.*readMember(Lanes{});
    auto &mix = session.*readMember(MixBuffer{});
    auto begin = [&](unsigned count, unsigned period = 512, unsigned rate = 48000) {
        return session.startMulti(lanes, count, rate, period, 0, format, started);
    };
    for (unsigned i = 0; i < 16; ++i)
        lanes[i] = {path + std::to_string(i), "", 2, 0, 0};
    auto clean = [&] {
        assert(!opened && !session.isHealthRunning() && !mix.capacity());
        for (unsigned i = 0; i < 16; ++i)
        {
            assert(!slots[i].writer.ringSamplesForTesting() && !slots[i].workBuffer.capacity());
            assert(!studioFileExists(lanes[i].path));
        }
    };
    const auto before = opens;
    for (float db : {NAN, INFINITY, -INFINITY, 800.f})
    {
        lanes[0].gainDb = db;
        assert(begin(2) == invalidParameter && opens == before);
    }
    lanes[0].gainDb = 0;
    lanes[1].offset = -1;
    assert(begin(2) == invalidParameter && opens == before);
    lanes[1].offset = 0;
    lanes[1].mirrorPath = lanes[0].path;
    assert(begin(2) == invalidParameter && opens == before);
    lanes[1].mirrorPath.clear();
    assert(begin(16, 65536, 1200000) == outOfMemory && opens == before);
    clean();
    for (unsigned period : {512, 65536})
    {
        assert(begin(16, period) == noError);
        for (auto &slot : slots)
            assert(slot.writer.ringSamplesForTesting() == 2 * (period == 512 ? 96000 : 524288));
        assert(session.cancel() == noError);
        clean();
    }
    lanes[0].channels = 1;
    lanes[1].gainDb = -6;
    lanes[2].offset = 2;
    lanes[3].channels = 1;
    lanes[3].offset = 3;
    lanes[3].gainDb = 6;
    {
        CaptureMonitor::OutputReplacement replacing;
        CaptureMonitor::adoptOutput({1, 2, true, 48000, 512});
    }
    format.listenOnly = true;
    assert(begin(2) == noError);
    assert(CaptureMonitor::enable(1, CaptureMonitor::state().generation) ==
           CaptureMonitor::Allowed::yes);
    const auto permit = CaptureMonitor::permission();
    std::vector<float> blank(512);
    CaptureMonitor::push(permit, blank.data(), 512, 1);
    const auto beforeMix = readMember(WriteIndex{})->load();
    opened->onData(opened, nullptr, firstBlock, 1);
    assert(readMember(WriteIndex{})->load() == beforeMix + 1);
    auto &slot = readMember(Slots{})(beforeMix);
    const float gain = std::pow(10.f, -6.f / 20.f);
    assert(std::fabs(slot.left.load() - (.25f + .25f * gain) / std::sqrt(2.f)) < 1e-6f);
    assert(std::fabs(slot.right.load() - (.25f - .5f * gain) / std::sqrt(2.f)) < 1e-6f);
    assert(session.cancel() == noError);
    clean();
    format.listenOnly = false;
    immediate = failStart = true;
    assert(begin(4) == unknownError);
    clean();
    failStart = false;
    for (unsigned count : {2, 4})
    {
        immediate = true;
        assert(begin(count) == noError);
        immediate = false;
        std::vector<float> data(4100 * 4);
        for (unsigned i = 0; i < data.size(); ++i)
            data[i] = firstBlock[i % 4] * (i % 11) / 16;
        opened->onData(opened, nullptr, data.data(), 4100);
        CaptureBatch<CaptureStopInfo> stopped;
        assert(session.stopMulti(count, &stopped) == noError && stopped.frames == 4101);
        for (unsigned i = 0; i < count; ++i)
        {
            const auto &lane = lanes[i];
            const float gain = std::pow(10.f, lane.gainDb / 20.f);
            std::ifstream file(lane.path, std::ios::binary);
            file.seekg(80);
            assert(stopped.lanes[i].frameCount == 4101 && !stopped.lanes[i].writerFailed);
            for (unsigned f = 0; f <= 4100; ++f)
            {
                const auto *input = f ? data.data() + (f - 1) * 4 : firstBlock;
                for (unsigned c = 0; c < lane.channels; ++c)
                {
                    float sample;
                    assert(file.read(reinterpret_cast<char *>(&sample), sizeof(float)));
                    assert(sample == input[lane.offset + c] * gain);
                }
            }
            assert(file.peek() == EOF && !remove(lane.path.c_str()));
        }
        clean();
    }

    // Closing one stream for writes must not prevent finalizing its siblings.
    assert(begin(2) == noError);
    assert(freopen(lanes[0].path.c_str(), "rb", slots[0].file));
    opened->onData(opened, nullptr, firstBlock, 1);
    CaptureBatch<CaptureStopInfo> partial;
    assert(session.stopMulti(2, &partial) == noError && partial.frames == 1);
    assert(partial.lanes[0].writerFailed && partial.lanes[0].frameCount == 0);
    assert(!partial.lanes[1].writerFailed && partial.lanes[1].frameCount == 1);
    for (unsigned i = 0; i < 2; ++i)
        assert(!remove(lanes[i].path.c_str()));
    clean();

    static std::atomic<bool> sibling{false};
    slots[0].writer.beforePauseAnswerForTesting = [](uint64_t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    };
    slots[1].writer.beforePauseAnswerForTesting = [](uint64_t) { sibling.store(true); };
    assert(begin(4) == noError);
    CaptureBatch<CapturePauseInfo> paused;
    const auto then = std::chrono::steady_clock::now();
    std::thread observer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        assert(sibling.load());
    });
    assert(session.pauseMulti(4, &paused) == captureControlOk);
    observer.join();
    assert(std::chrono::steady_clock::now() - then < std::chrono::milliseconds(2180));
    assert(!paused.lanes[0].flushed && paused.lanes[1].flushed && paused.lanes[3].flushed);
    CaptureResumeInfo resumed{};
    assert(session.resume(&resumed) == captureControlOk);
    assert(session.cancel() == noError);
    slots[0].writer.beforePauseAnswerForTesting = nullptr;
    slots[1].writer.beforePauseAnswerForTesting = nullptr;
    clean();

    for (auto &lane : lanes)
    {
        const auto original = lane.path;
        lane.path = path + "/missing.wav";
        assert(begin(16) == fileLoadFailed);
        lane.path = original;
        clean();
    }
    std::ofstream(lanes[3].path) << "keep";
    assert(begin(4) == invalidParameter && std::ifstream(lanes[3].path).peek() == 'k');
    assert(!remove(lanes[3].path.c_str()));
    assert(!symlink(lanes[0].path.c_str(), lanes[3].path.c_str()));
    assert(begin(4) == invalidParameter);
    assert(!unlink(lanes[3].path.c_str()));
    clean();
    format.mirrorFormat = captureMirrorWavPack;
    format.mirrorBitsPerSample = 24;
    lanes[0].mirrorPath = path + ".wv";
    lanes[1].mirrorPath = path + "/missing.wv";
    assert(begin(2) == noError && started[0].mirrorActive && !started[1].mirrorActive);
    assert(session.cancel() == noError && !studioFileExists(lanes[0].mirrorPath));
    lanes[1].mirrorPath = path + ".alias";
    assert(!symlink(lanes[0].path.c_str(), lanes[1].mirrorPath.c_str()));
    assert(begin(2) == invalidParameter);
    assert(!unlink(lanes[1].mirrorPath.c_str()));
    clean();
    // Neither spelling exists at preflight. Lane 0 creates the collision.
    const auto sentinel = path + ".keep";
    std::ofstream(sentinel) << "untouched";
    auto collide = [&](std::string &destination, const std::string &source) {
        const auto original = destination;
        destination = source;
        destination.insert(source.rfind('/') + 1, "./");
        assert(!studioFileExists(source) && !studioFileExists(destination));
        const auto beforeOpen = opens;
        assert(begin(2) == invalidParameter && opens == beforeOpen + 1);
        clean();
        assert(!studioFileExists(lanes[0].mirrorPath));
        assert(!studioFileExists(lanes[1].mirrorPath));
        std::string contents;
        std::ifstream(sentinel) >> contents;
        assert(contents == "untouched");
        destination = original;
    };
    collide(lanes[1].path, lanes[0].path);
    collide(lanes[1].mirrorPath, lanes[0].path);
    collide(lanes[1].path, lanes[0].mirrorPath);
    collide(lanes[1].mirrorPath, lanes[0].mirrorPath);
    assert(!remove(sentinel.c_str()));
    format.mirrorFormat = captureMirrorNone;
    for (int n = 0; n < 512; ++n)
    {
        oom::arm(n);
        PlayerErrors status;
        try { status = begin(4); }
        catch (const std::bad_alloc &) { status = outOfMemory; }
        const bool injected = oom::disarm();
        if (status == noError)
            session.cancel();
        else
            assert(status == outOfMemory);
        clean();
        if (!injected)
        {
            assert(status == noError && n > 16);
            std::cout << "V4 allocations exercised: " << n << std::endl;
            break;
        }
        assert(n < 511);
    }
    player.mInited = false;
    multiExports(path, uid);
}
