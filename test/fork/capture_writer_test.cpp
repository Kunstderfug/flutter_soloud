#include "../../src/capture/capture_processing.h"
#include "../../src/capture/capture_writer.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
    bool nearlyEqual(float actual, float expected, float tolerance = 0.0001f)
    {
        return std::fabs(actual - expected) <= tolerance;
    }
}

int main()
{
    // Park the consumer after its empty read, then publish audio and overflow.
    {
        static std::atomic<int> phase{0};
        FILE *a = tmpfile(), *b = tmpfile();
        CaptureWriter slow, fast;
        assert(slow.startForTesting(a, 1, 2, nullptr));
        assert(fast.startForTesting(b, 1, 8, nullptr));
        slow.beforeSilenceForTesting = [] {
            if (phase.load() == 0)
            {
                phase.store(1);
                while (phase.load() == 1)
                    std::this_thread::yield();
            }
        };
        std::thread reader([&] { slow.drainForTesting(); });
        while (!phase.load())
            std::this_thread::yield();
        const float input[] = {1, 2, 3, 4, 5};
        assert(slow.enqueue(input, 2));
        assert(!slow.enqueue(input + 2, 1));
        assert(!slow.enqueue(input + 3, 1));
        assert(fast.enqueue(input, 4));
        phase.store(2);
        reader.join();
        assert(slow.enqueue(input + 4, 1) && fast.enqueue(input + 4, 1));
        slow.drainForTesting();
        fast.drainForTesting();
        rewind(a);
        rewind(b);
        for (int i = 0; i < 5; ++i)
        {
            float x, y;
            assert(fread(&x, sizeof(float), 1, a) && fread(&y, sizeof(float), 1, b));
            assert(y == input[i] && x == (i == 2 || i == 3 ? 0 : y));
        }
        assert(slow.stats().silenceFrames == 2 && slow.stats().overflowFrames == 2);
        fclose(a);
        fclose(b);
    }

    // Exercise the exact gain transform used by the capture callback. +6 dB
    // should be approximately a 2x linear multiplier.
    const float input[] = {0.1f, -0.2f, 0.25f};
    float gained[3] = {};
    const float gain6Db = std::pow(10.0f, 6.0f / 20.0f);
    applyCaptureGain(input, 3, gain6Db, gained);
    assert(nearlyEqual(gained[0], input[0] * gain6Db));
    assert(nearlyEqual(gained[1], input[1] * gain6Db));
    assert(nearlyEqual(gained[2] / input[2], 2.0f, 0.01f));

    FILE *file = tmpfile();
    assert(file != nullptr);
    CaptureWriter writer;
    // Multiplying by two must not wrap into a tiny ring.
    assert(!writer.startForTesting(file, 2, UINT64_MAX / 2 + 2, nullptr));
    assert(!writer.startForTesting(file, 2, SIZE_MAX / sizeof(float), nullptr));
    assert(writer.startForTesting(file, 1, 2, nullptr));

    const float first[] = {1.0f, 2.0f};
    const float overflow[] = {3.0f, 4.0f, 5.0f};
    const float laterWhileOverflowed[] = {6.0f};
    const float recovered[] = {7.0f};
    assert(writer.enqueue(first, 2));
    assert(!writer.enqueue(overflow, 3));
    assert(!writer.enqueue(laterWhileOverflowed, 1));
    writer.drainForTesting();
    assert(writer.enqueue(recovered, 1));
    writer.drainForTesting();

    const CaptureWriterStats stats = writer.stats();
    assert(stats.frameCount == 7);
    assert(stats.overflowFrames == 4);
    assert(stats.silenceFrames == 4);
    assert(!stats.failed);

    assert(fflush(file) == 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    std::vector<float> output(7);
    assert(fread(output.data(), sizeof(float), output.size(), file) ==
           output.size());
    assert(output[0] == 1.0f);
    assert(output[1] == 2.0f);
    for (size_t i = 2; i < 6; ++i)
        assert(output[i] == 0.0f);
    assert(output[6] == 7.0f);

    fclose(file);

    // Pause support: flushForPause() returns once the writer thread has
    // written every queued frame, and the file then holds all of them. With
    // no writer thread nobody answers, so it reports false.
    {
        FILE *noThread = tmpfile();
        assert(noThread != nullptr);
        CaptureWriter idle;
        assert(idle.startForTesting(noThread, 1, 8, nullptr));
        const float one[] = {1.0f};
        assert(idle.enqueue(one, 1));
        assert(!idle.flushForPause(20).flushed);
        idle.drainForTesting();
        fclose(noThread);
    }
    {
        FILE *threaded = tmpfile();
        assert(threaded != nullptr);
        CaptureWriter live;
        assert(live.start(threaded, 48000, 2, 256, nullptr));
        std::vector<float> block(256 * 2);
        for (size_t i = 0; i < block.size(); ++i)
            block[i] = static_cast<float>(i + 1);
        for (int i = 0; i < 40; ++i)
            assert(live.enqueue(block.data(), 256));
        const CaptureFlushResult paused = live.flushForPause(2000);
        assert(paused.flushed);
        assert(paused.fileFrameCount == 40 * 256);
        assert(paused.mirrorFrameCount == 0);
        assert(live.stats().frameCount == 40 * 256);
        // The flush leaves every queued byte in the file.
        const long size = ftell(threaded);
        assert(size == static_cast<long>(40 * 256 * 2 * sizeof(float)));
        // Nothing was queued meanwhile: a second pause reports the same.
        assert(live.flushForPause(2000).fileFrameCount == 40 * 256);
        // Writing resumes after the wait as before.
        assert(live.enqueue(block.data(), 256));
        assert(live.flushForPause(2000).flushed);
        assert(live.stats().frameCount == 41 * 256);
        live.stop();
        fclose(threaded);
    }
    return 0;
}
