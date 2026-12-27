// The 24-bit capture path, the live FLAC and Opus mirrors, the writer's flush
// and pause barrier, and the Studio file codecs. Runs without an engine or an
// audio device. Built and run by run_studio_codecs_test.sh.
#include "../../src/capture/capture_format.h"
#include "../../src/capture/capture_processing.h"
#include "../../src/capture/capture_writer.h"
#include "../../src/capture/pcm24.h"
#include "../../src/capture/studio_file.h"
#include "../../src/capture/wav_file.h"
#include "../../src/fork/fork_bindings.h"

#include <FLAC/stream_decoder.h>
#include <ogg/ogg.h>

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#define CHECK(condition)                                              \
    do                                                                \
    {                                                                 \
        if (!(condition))                                             \
        {                                                             \
            std::cerr << __FILE__ << ":" << __LINE__                  \
                      << ": failed: " #condition << std::endl;        \
            std::exit(1);                                             \
        }                                                             \
    } while (false)

namespace
{
    std::string gDir;

    std::string path(const std::string &name) { return gDir + "/" + name; }

    std::vector<uint8_t> readFile(const std::string &name)
    {
        std::vector<uint8_t> bytes;
        FILE *file = fopen(name.c_str(), "rb");
        CHECK(file != nullptr);
        uint8_t buffer[4096];
        size_t count = 0;
        while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0)
            bytes.insert(bytes.end(), buffer, buffer + count);
        fclose(file);
        return bytes;
    }

    void writeFile(const std::string &name, const std::vector<uint8_t> &bytes)
    {
        FILE *file = fopen(name.c_str(), "wb");
        CHECK(file != nullptr);
        CHECK(fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size());
        fclose(file);
    }

    bool exists(const std::string &name)
    {
        FILE *file = fopen(name.c_str(), "rb");
        if (file != nullptr)
            fclose(file);
        return file != nullptr;
    }

    uint32_t le32(const std::vector<uint8_t> &bytes, size_t at)
    {
        return bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) |
               (static_cast<uint32_t>(bytes[at + 3]) << 24);
    }

    uint16_t le16(const std::vector<uint8_t> &bytes, size_t at)
    {
        return static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8));
    }

    // Two tones and some noise, so that a shift by one frame shows. The
    // channels differ.
    std::vector<float> makeSignal(size_t frames, unsigned int channels)
    {
        std::vector<float> samples(frames * channels);
        uint32_t random = 1;
        for (size_t i = 0; i < frames; ++i)
        {
            for (unsigned int c = 0; c < channels; ++c)
            {
                random = random * 1664525u + 1013904223u;
                const double t = static_cast<double>(i) / 48000.0;
                samples[i * channels + c] = static_cast<float>(
                    0.3 * std::sin(2 * M_PI * (440.0 + 220.0 * c) * t) +
                    0.2 * std::sin(2 * M_PI * 3100.0 * t) +
                    0.01 * (random / 4294967296.0 - 0.5));
            }
        }
        return samples;
    }

    void writeWav(const std::string &name, const std::vector<float> &samples,
                  unsigned int channels, unsigned int bits,
                  unsigned int rate = 48000)
    {
        FILE *file = fopen(name.c_str(), "wb+");
        CHECK(file != nullptr);
        CHECK(writeCaptureWavHeader(file, rate, channels, bits));
        for (const float sample : samples)
        {
            uint8_t bytes[4];
            if (bits == 24)
                packPcm24(quantizePcm24(sample), bytes);
            else
                memcpy(bytes, &sample, 4);
            CHECK(fwrite(bytes, 1, bits / 8, file) == bits / 8);
        }
        CHECK(finalizeCaptureWav(file, samples.size() * bits / 8));
        CHECK(fclose(file) == 0);
    }

    struct DecodedFlac
    {
        std::vector<int32_t> samples;
        unsigned int bits = 0;
        unsigned int channels = 0;
        uint64_t totalFrames = 0;
        bool failed = false;
    };

    FLAC__StreamDecoderWriteStatus onFlacWrite(const FLAC__StreamDecoder *,
                                               const FLAC__Frame *frame,
                                               const FLAC__int32 *const *data,
                                               void *client)
    {
        auto *out = static_cast<DecodedFlac *>(client);
        for (unsigned int i = 0; i < frame->header.blocksize; ++i)
            for (unsigned int c = 0; c < frame->header.channels; ++c)
                out->samples.push_back(data[c][i]);
        return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    }

    void onFlacMetadata(const FLAC__StreamDecoder *,
                        const FLAC__StreamMetadata *metadata, void *client)
    {
        auto *out = static_cast<DecodedFlac *>(client);
        if (metadata->type != FLAC__METADATA_TYPE_STREAMINFO)
            return;
        out->bits = metadata->data.stream_info.bits_per_sample;
        out->channels = metadata->data.stream_info.channels;
        out->totalFrames = metadata->data.stream_info.total_samples;
    }

    void onFlacError(const FLAC__StreamDecoder *,
                     FLAC__StreamDecoderErrorStatus, void *client)
    {
        static_cast<DecodedFlac *>(client)->failed = true;
    }

    DecodedFlac decodeFlac(const std::string &name)
    {
        DecodedFlac out;
        FLAC__StreamDecoder *decoder = FLAC__stream_decoder_new();
        CHECK(decoder != nullptr);
        FLAC__stream_decoder_set_md5_checking(decoder, true);
        CHECK(FLAC__stream_decoder_init_file(
                  decoder, name.c_str(), onFlacWrite, onFlacMetadata,
                  onFlacError, &out) == FLAC__STREAM_DECODER_INIT_STATUS_OK);
        FLAC__stream_decoder_process_until_end_of_stream(decoder);
        // Also checks the MD5 of the samples.
        if (!FLAC__stream_decoder_finish(decoder))
            out.failed = true;
        FLAC__stream_decoder_delete(decoder);
        return out;
    }

    std::vector<int32_t> pcm24Of(const std::vector<float> &samples)
    {
        std::vector<int32_t> out;
        for (const float sample : samples)
            out.push_back(quantizePcm24(sample));
        return out;
    }

    std::vector<float> decodeOpus(const std::string &name,
                                  StudioOpusInfo *info,
                                  uint32_t blockFrames = 777)
    {
        uint64_t handle = 0;
        CHECK(studioOpusDecoderOpen(name.c_str(), &handle, info) ==
              studioCodecOk);
        CHECK(handle != 0);
        std::vector<float> out;
        std::vector<float> block(blockFrames * info->channels);
        while (true)
        {
            uint32_t frames = 0;
            CHECK(studioOpusDecoderRead(handle, block.data(), blockFrames,
                                        &frames) == studioCodecOk);
            if (frames == 0)
                break;
            out.insert(out.end(), block.begin(),
                       block.begin() + frames * info->channels);
        }
        CHECK(studioOpusDecoderClose(handle) == studioCodecOk);
        CHECK(studioOpusDecoderClose(handle) == studioCodecOk);
        uint32_t frames = 0;
        CHECK(studioOpusDecoderRead(handle, block.data(), blockFrames,
                                    &frames) == studioCodecInvalidArgument);
        return out;
    }

    // Energy of the difference when [decoded] is read [lag] frames later.
    double errorAtLag(const std::vector<float> &source,
                      const std::vector<float> &decoded,
                      unsigned int channels, int lag)
    {
        const long frames = static_cast<long>(source.size() / channels);
        double error = 0;
        for (long i = 8; i + 8 < frames; ++i)
        {
            const double difference =
                source[i * channels] - decoded[(i + lag) * channels];
            error += difference * difference;
        }
        return error;
    }

    void checkOpusFile(const std::string &name,
                       const std::vector<float> &source,
                       unsigned int channels)
    {
        const uint64_t frames = source.size() / channels;
        StudioOpusInfo info{};
        CHECK(studioCountOpusFrames(name.c_str(), &info) == studioCodecOk);
        CHECK(info.sampleRate == 48000);
        CHECK(info.channels == channels);
        CHECK(info.preSkip > 0);
        CHECK(info.playableFrames == frames);
        CHECK(info.finalGranule ==
              static_cast<int64_t>(info.preSkip + frames));
        CHECK(info.rawDecodedFrames == info.finalGranule + info.endTrim);
        StudioOpusInfo openInfo{};
        const std::vector<float> decoded = decodeOpus(name, &openInfo);
        CHECK(memcmp(&info, &openInfo, sizeof(info)) == 0);
        CHECK(decoded.size() == source.size());
        // The block size does not change what is read.
        CHECK(decodeOpus(name, &openInfo, 1920) == decoded);
        if (frames < 4800)
            return;
        // First and last frames line up: no other shift fits better.
        const double aligned = errorAtLag(source, decoded, channels, 0);
        for (const int lag : {-3, -2, -1, 1, 2, 3})
            CHECK(errorAtLag(source, decoded, channels, lag) > aligned * 4);
        // The last frames are music, not padding.
        double tail = 0;
        double tailError = 0;
        for (size_t i = source.size() - 200 * channels; i < source.size(); ++i)
        {
            tail += source[i] * source[i];
            tailError += (source[i] - decoded[i]) * (source[i] - decoded[i]);
        }
        CHECK(tailError < tail * 0.25);
    }

    struct Take
    {
        CaptureFlushResult lastPause;
        bool mirrorSucceeded = false;
        CaptureWriterStats stats;
    };

    // Records [samples] the way a session does, pausing after every
    // [pauseEveryBlocks] blocks.
    Take record(const std::vector<float> &samples, unsigned int channels,
                const CaptureFormat &format, const std::string &wavPath,
                const std::string &mirrorPath, uint32_t blockFrames,
                int pauseEveryBlocks = 0)
    {
        Take take;
        FILE *file = openStudioFile(wavPath, "wb+");
        CHECK(file != nullptr);
        CHECK(writeCaptureWavHeader(file, 48000, channels,
                                    format.wavBitsPerSample));
        CaptureMirror mirror;
        CHECK(mirror.prepare(mirrorPath, format, 48000, channels));
        CaptureWriter writer;
        CHECK(writer.start(file, 48000, channels, blockFrames, &mirror,
                           format.wavBitsPerSample));
        const size_t total = samples.size() / channels;
        int block = 0;
        for (size_t at = 0; at < total;)
        {
            const auto count =
                static_cast<uint32_t>(std::min<size_t>(blockFrames, total - at));
            if (!writer.enqueue(&samples[at * channels], count))
            {
                CHECK(false); // The ring holds 2 s; drained below.
            }
            at += count;
            ++block;
            if ((pauseEveryBlocks > 0 && block % pauseEveryBlocks == 0) ||
                block % 50 == 0)
            {
                take.lastPause = writer.flushForPause(5000);
                CHECK(take.lastPause.flushed);
                CHECK(take.lastPause.fileFrameCount == at);
                if (mirror.format() != captureMirrorNone)
                    CHECK(take.lastPause.mirrorFrameCount == at);
            }
        }
        writer.stop();
        take.stats = writer.stats();
        CHECK(take.stats.frameCount == total);
        CHECK(!take.stats.failed);
        CHECK(finalizeCaptureWav(
            file, total * channels * (format.wavBitsPerSample / 8)));
        CHECK(fclose(file) == 0);
        take.mirrorSucceeded = mirror.active() && mirror.finish(false);
        return take;
    }

    CaptureFormat makeFormat(unsigned int wavBits, unsigned int mirror)
    {
        CaptureFormat format;
        format.wavBitsPerSample = wavBits;
        format.mirrorFormat = mirror;
        format.mirrorBitsPerSample = 24;
        format.mirrorBitrate = 128000;
        format.strict = true;
        return format;
    }

    // ---------------------------------------------------------------- tests

    void testQuantizer()
    {
        const float inf = std::numeric_limits<float>::infinity();
        CHECK(quantizePcm24(-1.0f) == -8388608);
        CHECK(quantizePcm24(1.0f) == 8388607);
        CHECK(quantizePcm24(3.0f) == 8388607);
        CHECK(quantizePcm24(-3.0f) == -8388608);
        CHECK(quantizePcm24(0.5f) == 4194304);
        CHECK(quantizePcm24(-0.5f) == -4194304);
        CHECK(quantizePcm24(0.0f) == 0);
        CHECK(quantizePcm24(inf) == 0);
        CHECK(quantizePcm24(-inf) == 0);
        CHECK(quantizePcm24(std::nanf("")) == 0);
        // Every value survives packing and the trip through float.
        for (int32_t value = -8388608; value <= 8388607; value += 11)
        {
            uint8_t bytes[3];
            packPcm24(value, bytes);
            CHECK(unpackPcm24(bytes) == value);
            CHECK(quantizePcm24(pcm24ToFloat(value)) == value);
        }
        uint8_t bytes[3];
        packPcm24(8388607, bytes);
        CHECK(unpackPcm24(bytes) == 8388607);
        CHECK(quantizePcm24(pcm24ToFloat(8388607)) == 8388607);
    }

    void testLevelsAreAfterGainAndBeforeClipping()
    {
        const float input[] = {0.8f, -0.9f, 0.1f, 0.0f};
        float gained[4];
        applyCaptureGain(input, 4, 2.0f, gained);
        float peak = 0;
        float rms = 0;
        measureCaptureLevel(gained, 4, &peak, &rms);
        CHECK(std::fabs(peak - 1.8f) < 1e-6f);
        CHECK(rms > 1.0f);
    }

    void testFormatValidation()
    {
        const auto check = [](CaptureFormat format, unsigned int rate,
                              unsigned int channels) {
            return validateCaptureFormat(format, rate, channels, "a.wav",
                                         "a.mirror");
        };
        CHECK(check(makeFormat(24, captureMirrorNone), 44100, 1) == noError);
        CHECK(check(makeFormat(32, captureMirrorFlac), 44100, 2) == noError);
        CHECK(check(makeFormat(24, captureMirrorOpus), 48000, 2) == noError);
        for (const unsigned int bits : {0u, 8u, 16u, 25u, 64u})
            CHECK(check(makeFormat(bits, captureMirrorNone), 48000, 1) ==
                  invalidParameter);
        for (const unsigned int channels : {0u, 3u, 6u})
            CHECK(check(makeFormat(24, captureMirrorNone), 48000, channels) ==
                  invalidParameter);
        CHECK(check(makeFormat(24, 4), 48000, 1) == invalidParameter);
        CHECK(check(makeFormat(24, captureMirrorOpus), 44100, 1) ==
              audioFormatNotSupported);
        CaptureFormat format = makeFormat(24, captureMirrorOpus);
        for (const unsigned int bitrate : {0u, 5999u, 510001u})
        {
            format.mirrorBitrate = bitrate;
            CHECK(check(format, 48000, 1) == audioFormatNotSupported);
        }
        format = makeFormat(24, captureMirrorFlac);
        format.mirrorBitsPerSample = 16;
        CHECK(check(format, 48000, 1) == audioFormatNotSupported);
        format = makeFormat(24, captureMirrorFlac);
        CHECK(validateCaptureFormat(format, 48000, 1, "a.wav", "") ==
              invalidParameter);
        CHECK(validateCaptureFormat(format, 48000, 1, "a.wav", "a.wav") ==
              invalidParameter);
    }

    void testNativeChannels()
    {
        ma_device_info info{};
        CHECK(captureNativeChannels(info) == 0);
        info.nativeDataFormatCount = 1;
        info.nativeDataFormats[0].channels = 1;
        CHECK(captureNativeChannels(info) == 1);
        info.nativeDataFormats[0].channels = 8;
        CHECK(captureNativeChannels(info) == 2);
    }

    void testWavFiles()
    {
        // An odd number of data bytes gets one pad byte that only the RIFF
        // size counts.
        const std::vector<float> odd = {0.5f, -1.0f, 1.0f};
        writeWav(path("odd.wav"), odd, 1, 24);
        const std::vector<uint8_t> bytes = readFile(path("odd.wav"));
        CHECK(bytes.size() == 44 + 9 + 1);
        CHECK(bytes.back() == 0);
        CHECK(le32(bytes, 4) == bytes.size() - 8);
        CHECK(le16(bytes, 20) == 1);
        CHECK(le16(bytes, 22) == 1);
        CHECK(le32(bytes, 24) == 48000);
        CHECK(le32(bytes, 28) == 48000 * 3);
        CHECK(le16(bytes, 32) == 3);
        CHECK(le16(bytes, 34) == 24);
        CHECK(le32(bytes, 40) == 9);
        CHECK(unpackPcm24(&bytes[44]) == 4194304);
        CHECK(unpackPcm24(&bytes[47]) == -8388608);
        CHECK(unpackPcm24(&bytes[50]) == 8388607);

        writeWav(path("float.wav"), {0.5f, -2.0f}, 2, 32);
        const std::vector<uint8_t> floats = readFile(path("float.wav"));
        CHECK(floats.size() == 52);
        CHECK(le16(floats, 20) == 3);
        CHECK(le16(floats, 32) == 8);
        CHECK(le16(floats, 34) == 32);
    }

    void testLiveFlac()
    {
        for (const unsigned int channels : {1u, 2u})
        {
            std::vector<float> samples = makeSignal(30001, channels);
            // Beyond full scale, exactly full scale, and not a number.
            samples[10] = 1.7f;
            samples[11] = -1.7f;
            samples[12] = -1.0f;
            samples[13] = 1.0f;
            samples[14] = std::nanf("");
            samples[15] = 0.99999994f;
            const std::vector<int32_t> expected = pcm24Of(samples);
            for (const unsigned int bits : {24u, 32u})
            {
                const Take take = record(
                    samples, channels, makeFormat(bits, captureMirrorFlac),
                    path("live.wav"), path("live.flac"), 333, 7);
                CHECK(take.mirrorSucceeded);
                const DecodedFlac live = decodeFlac(path("live.flac"));
                CHECK(!live.failed);
                CHECK(live.bits == 24);
                CHECK(live.channels == channels);
                CHECK(live.totalFrames == 30001);
                CHECK(live.samples == expected);
                // The same WAV encoded afterwards gives the same samples.
                CHECK(studioEncodeWavToFlac(path("live.wav").c_str(),
                                            path("late.flac").c_str(),
                                            24) == studioCodecOk);
                const DecodedFlac late = decodeFlac(path("late.flac"));
                CHECK(!late.failed);
                CHECK(late.samples == expected);
                CHECK(late.totalFrames == 30001);

                const std::vector<uint8_t> wav = readFile(path("live.wav"));
                if (bits == 32)
                {
                    // The float WAV keeps what is above full scale.
                    float loud = 0;
                    memcpy(&loud, &wav[44 + 10 * 4], 4);
                    CHECK(loud == 1.7f);
                    continue;
                }
                for (size_t i = 0; i < expected.size(); ++i)
                    CHECK(unpackPcm24(&wav[44 + i * 3]) == expected[i]);
            }
        }
    }

    void testLiveOpus()
    {
        // Around the 960-frame packet and the 312-frame pre-skip.
        for (const size_t frames : {1, 119, 312, 647, 648, 649, 959, 960, 961,
                                    1608, 1920, 48000, 100003})
        {
            for (const unsigned int channels : {1u, 2u})
            {
                const std::vector<float> samples =
                    makeSignal(frames, channels);
                const Take take = record(
                    samples, channels, makeFormat(24, captureMirrorOpus),
                    path("live.wav"), path("live.opus"), 441, 3);
                CHECK(take.mirrorSucceeded);
                checkOpusFile(path("live.opus"), samples, channels);
                // Pauses leave no trace in the sound, and encoding the WAV
                // afterwards hears the same input.
                CHECK(studioEncodeWavToOpus(path("live.wav").c_str(),
                                            path("late.opus").c_str(),
                                            128000) == studioCodecOk);
                StudioOpusInfo info{};
                CHECK(decodeOpus(path("live.opus"), &info) ==
                      decodeOpus(path("late.opus"), &info));
            }
        }
        // About 128 kbit/s.
        const std::vector<float> samples = makeSignal(48000 * 10, 2);
        writeWav(path("ten.wav"), samples, 2, 24);
        CHECK(studioEncodeWavToOpus(path("ten.wav").c_str(),
                                    path("ten.opus").c_str(),
                                    128000) == studioCodecOk);
        const size_t size = readFile(path("ten.opus")).size();
        CHECK(size > 90000 && size < 230000);
    }

    void testStandaloneEncoders()
    {
        for (const unsigned int channels : {1u, 2u})
        {
            for (const unsigned int bits : {24u, 32u})
            {
                std::vector<float> samples = makeSignal(12345, channels);
                writeWav(path("in.wav"), samples, channels, bits);
                CHECK(studioEncodeWavToFlac(path("in.wav").c_str(),
                                            path("out.flac").c_str(),
                                            24) == studioCodecOk);
                const DecodedFlac flac = decodeFlac(path("out.flac"));
                CHECK(!flac.failed);
                CHECK(flac.samples == pcm24Of(samples));
                CHECK(studioEncodeWavToOpus(path("in.wav").c_str(),
                                            path("out.opus").c_str(),
                                            128000) == studioCodecOk);
                checkOpusFile(path("out.opus"), samples, channels);
            }
        }
        // Names outside ASCII.
        const std::string name = path("Übung – 練習.opus");
        CHECK(studioEncodeWavToOpus(path("in.wav").c_str(), name.c_str(),
                                    128000) == studioCodecOk);
        StudioOpusInfo info{};
        CHECK(studioCountOpusFrames(name.c_str(), &info) == studioCodecOk);
        CHECK(info.playableFrames == 12345);
    }

    int gFaultError = 0;
    StudioFileOperation gFaultOperation = studioFileWrite;
    int gFaultAfter = 0;

    int injectFault(StudioFileOperation operation)
    {
        if (operation != gFaultOperation)
            return 0;
        return gFaultAfter-- > 0 ? 0 : gFaultError;
    }

    void testErrors()
    {
        writeWav(path("in.wav"), makeSignal(48000, 1), 1, 24);
        const std::string in = path("in.wav");
        const std::string out = path("error.out");
        const auto flac = [&](const std::string &from, uint32_t bits = 24) {
            return studioEncodeWavToFlac(from.c_str(), out.c_str(), bits);
        };
        const auto opus = [&](const std::string &from,
                              uint32_t bitrate = 128000) {
            return studioEncodeWavToOpus(from.c_str(), out.c_str(), bitrate);
        };

        CHECK(studioEncodeWavToFlac(nullptr, out.c_str(), 24) ==
              studioCodecInvalidArgument);
        CHECK(studioEncodeWavToOpus(in.c_str(), "", 128000) ==
              studioCodecInvalidArgument);
        CHECK(studioEncodeWavToFlac(in.c_str(), in.c_str(), 24) ==
              studioCodecInvalidArgument);
        CHECK(flac(in, 16) == studioCodecUnsupported);
        CHECK(opus(in, 1) == studioCodecUnsupported);
        CHECK(flac(path("missing.wav")) == studioCodecIoError);
        CHECK(opus(path("missing.wav")) == studioCodecIoError);
        CHECK(studioEncodeWavToFlac(in.c_str(),
                                    path("no/such/dir.flac").c_str(), 24) ==
              studioCodecIoError);
        writeWav(path("rate.wav"), makeSignal(100, 1), 1, 24, 44100);
        CHECK(opus(path("rate.wav")) == studioCodecUnsupported);
        writeFile(path("text.wav"), std::vector<uint8_t>(100, 'x'));
        CHECK(flac(path("text.wav")) == studioCodecDamagedAudio);
        std::vector<uint8_t> cut = readFile(in);
        cut.resize(cut.size() / 2);
        writeFile(path("cut.wav"), cut);
        CHECK(flac(path("cut.wav")) == studioCodecDamagedAudio);
        CHECK(opus(path("cut.wav")) == studioCodecDamagedAudio);
        CHECK(!exists(out));

        // Every kind of storage failure is reported, a full disk by name, and
        // leaves no file.
        studioFileFaultForTesting = injectFault;
        for (const StudioFileOperation operation :
             {studioFileWrite, studioFileClose})
        {
            for (const int after : {0, 2})
            {
                if (operation == studioFileClose && after > 0)
                    continue;
                for (const int error : {ENOSPC, EIO})
                {
                    const StudioCodecResult expected =
                        error == ENOSPC ? studioCodecDiskFull
                                        : studioCodecIoError;
                    gFaultOperation = operation;
                    gFaultError = error;
                    gFaultAfter = after;
                    CHECK(flac(in) == expected);
                    CHECK(!exists(out));
                    gFaultAfter = after;
                    CHECK(opus(in) == expected);
                    CHECK(!exists(out));
                }
            }
        }
        // FLAC goes back to write its final header.
        gFaultOperation = studioFileSeek;
        gFaultError = EIO;
        gFaultAfter = 0;
        CHECK(flac(in) == studioCodecIoError);
        CHECK(!exists(out));
        studioFileFaultForTesting = nullptr;
        CHECK(flac(in) == studioCodecOk);
    }

    struct Page
    {
        size_t offset;
        size_t size;
    };

    // [growing]: the file is still being written and may end inside a page.
    std::vector<Page> pagesOf(const std::vector<uint8_t> &bytes,
                              bool growing = false)
    {
        std::vector<Page> pages;
        size_t at = 0;
        while (at + 27 <= bytes.size())
        {
            CHECK(memcmp(&bytes[at], "OggS", 4) == 0);
            size_t size = 27 + bytes[at + 26];
            for (unsigned int i = 0; i < bytes[at + 26]; ++i)
                size += at + 27 + i < bytes.size() ? bytes[at + 27 + i] : 0;
            if (growing && at + size > bytes.size())
                return pages;
            pages.push_back({at, size});
            at += size;
        }
        CHECK(growing || at == bytes.size());
        return pages;
    }

    std::vector<uint8_t> withGranule(std::vector<uint8_t> bytes,
                                     const Page &page, int64_t granule)
    {
        for (int i = 0; i < 8; ++i)
            bytes[page.offset + 6 + i] = static_cast<uint8_t>(
                static_cast<uint64_t>(granule) >> (8 * i));
        ogg_page ogg;
        ogg.header = &bytes[page.offset];
        ogg.header_len = 27 + bytes[page.offset + 26];
        ogg.body = ogg.header + ogg.header_len;
        ogg.body_len = static_cast<long>(page.size) - ogg.header_len;
        ogg_page_checksum_set(&ogg);
        return bytes;
    }

    void testMalformedOpus()
    {
        writeWav(path("in.wav"), makeSignal(100000, 2), 2, 24);
        CHECK(studioEncodeWavToOpus(path("in.wav").c_str(),
                                    path("good.opus").c_str(),
                                    128000) == studioCodecOk);
        const std::vector<uint8_t> good = readFile(path("good.opus"));
        const std::vector<Page> pages = pagesOf(good);
        CHECK(pages.size() > 4);
        StudioOpusInfo info{};
        const auto count = [&](const std::vector<uint8_t> &bytes) {
            writeFile(path("bad.opus"), bytes);
            uint64_t handle = 99;
            StudioOpusInfo openInfo{};
            const StudioCodecResult result = studioCountOpusFrames(
                path("bad.opus").c_str(), &openInfo);
            // Opening finds the same problem, before any audio is read.
            const StudioCodecResult opened = studioOpusDecoderOpen(
                path("bad.opus").c_str(), &handle, &openInfo);
            CHECK(opened == result);
            CHECK((handle == 0) == (opened != studioCodecOk));
            studioOpusDecoderClose(handle);
            return result;
        };
        CHECK(count(good) == studioCodecOk);
        CHECK(studioCountOpusFrames(path("good.opus").c_str(), &info) ==
              studioCodecOk);
        const Page last = pages.back();
        CHECK(count(withGranule(good, last, -1)) ==
              studioCodecMalformedGranule);
        CHECK(count(withGranule(good, last, 5)) ==
              studioCodecMalformedGranule);
        CHECK(count(withGranule(good, last, info.rawDecodedFrames + 1)) ==
              studioCodecMalformedGranule);
        CHECK(count(withGranule(good, pages[3], -1)) ==
              studioCodecMalformedGranule);
        CHECK(count(withGranule(good, pages[3], 1)) ==
              studioCodecMalformedGranule);
        // No last page, as after a crash.
        CHECK(count(std::vector<uint8_t>(good.begin(),
                                         good.begin() + last.offset)) ==
              studioCodecMalformedGranule);
        // A missing page, a cut page, a changed byte, trailing bytes.
        std::vector<uint8_t> bytes = good;
        bytes.erase(bytes.begin() + pages[3].offset,
                    bytes.begin() + pages[3].offset + pages[3].size);
        CHECK(count(bytes) == studioCodecDamagedAudio);
        bytes = good;
        bytes.resize(bytes.size() - 10);
        CHECK(count(bytes) != studioCodecOk);
        bytes = good;
        bytes[pages[3].offset + pages[3].size - 1] ^= 0x55;
        CHECK(count(bytes) == studioCodecDamagedAudio);
        bytes = good;
        bytes.push_back('x');
        CHECK(count(bytes) == studioCodecDamagedAudio);
        // Two files back to back are valid Ogg but not one take.
        bytes = good;
        bytes.insert(bytes.end(), good.begin(), good.end());
        CHECK(count(bytes) == studioCodecUnsupported);
        CHECK(count({}) == studioCodecDamagedAudio);
        // A pre-skip longer than the audio.
        writeWav(path("short.wav"), makeSignal(100, 1), 1, 24);
        CHECK(studioEncodeWavToOpus(path("short.wav").c_str(),
                                    path("short.opus").c_str(),
                                    128000) == studioCodecOk);
        std::vector<uint8_t> brief = readFile(path("short.opus"));
        const std::vector<Page> briefPages = pagesOf(brief);
        brief[briefPages[0].offset + 28 + 10] = 0xff;
        brief[briefPages[0].offset + 28 + 11] = 0xff;
        CHECK(count(withGranule(brief, briefPages[0], 0)) ==
              studioCodecMalformedGranule);

        CHECK(studioCountOpusFrames(path("missing.opus").c_str(), &info) ==
              studioCodecIoError);
        CHECK(studioCountOpusFrames(nullptr, &info) ==
              studioCodecInvalidArgument);
    }

    void waitFor(const std::function<bool()> &condition)
    {
        for (int i = 0; i < 1000 && !condition(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(condition());
    }

    // Everything recorded up to about a second ago is in the files while the
    // input keeps coming, without any pause.
    void testTimedFlush(unsigned int mirrorFormat)
    {
        const CaptureFormat format = makeFormat(24, mirrorFormat);
        const std::string wavPath = path("timed.wav");
        const std::string mirrorPath = path("timed.mirror");
        const std::vector<float> samples = makeSignal(480, 1);
        FILE *file = openStudioFile(wavPath, "wb+");
        CHECK(writeCaptureWavHeader(file, 48000, 1, 24));
        CaptureMirror mirror;
        CHECK(mirror.prepare(mirrorPath, format, 48000, 1));
        CaptureWriter writer;
        CHECK(writer.start(file, 48000, 1, 480, &mirror, 24));
        const auto start = std::chrono::steady_clock::now();
        uint64_t blocks = 0;
        while (std::chrono::steady_clock::now() - start <
               std::chrono::milliseconds(2300))
        {
            CHECK(writer.enqueue(samples.data(), 480));
            ++blocks;
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
        CHECK(writer.timedFlushesForTesting() == 2);
        // Nothing has been closed or paused yet.
        CHECK(readFile(wavPath).size() > 44 + 48000 * 3);
        if (mirrorFormat == captureMirrorFlac)
        {
            CHECK(decodeFlac(mirrorPath).samples.size() > 48000);
        }
        else
        {
            const std::vector<uint8_t> bytes = readFile(mirrorPath);
            CHECK(pagesOf(bytes, true).size() >= 4);
        }
        writer.stop();
        CHECK(mirror.finish(false));
        CHECK(finalizeCaptureWav(file, blocks * 480 * 3));
        fclose(file);
        if (mirrorFormat == captureMirrorOpus)
        {
            StudioOpusInfo info{};
            CHECK(studioCountOpusFrames(mirrorPath.c_str(), &info) ==
                  studioCodecOk);
            CHECK(info.playableFrames == blocks * 480);
        }
    }

    void testFlushWhileDrainingSilence()
    {
        const CaptureFormat format = makeFormat(24, captureMirrorOpus);
        FILE *file = openStudioFile(path("silence.wav"), "wb+");
        CaptureMirror mirror;
        CHECK(mirror.prepare(path("silence.opus"), format, 48000, 1));
        CaptureWriter writer;
        CHECK(writer.startForTesting(file, 1, 4, &mirror, 24));
        writer.setFlushIntervalForTesting(std::chrono::milliseconds(0));
        const std::vector<float> samples = makeSignal(9600, 1);
        CHECK(writer.enqueue(samples.data(), 4));
        CHECK(!writer.enqueue(samples.data(), 9600));
        writer.drainForTesting();
        CHECK(writer.stats().silenceFrames == 9600);
        CHECK(writer.timedFlushesForTesting() > 100);
        // On disk while the files are still open.
        CHECK(readFile(path("silence.wav")).size() == 9604 * 3);
        CHECK(pagesOf(readFile(path("silence.opus"))).size() > 5);
        CHECK(mirror.finish(false));
        fclose(file);
        StudioOpusInfo info{};
        CHECK(studioCountOpusFrames(path("silence.opus").c_str(), &info) ==
              studioCodecOk);
        CHECK(info.playableFrames == 9604);
    }

    std::atomic<bool> gHoldFirstAnswer{true};
    std::atomic<int> gAnswers{0};

    void holdFirstAnswer(uint64_t generation)
    {
        while (generation == 1 && gHoldFirstAnswer.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++gAnswers;
    }

    void testPauseBarrier()
    {
        const CaptureFormat format = makeFormat(24, captureMirrorOpus);
        FILE *file = openStudioFile(path("pause.wav"), "wb+");
        CaptureMirror mirror;
        CHECK(mirror.prepare(path("pause.opus"), format, 48000, 1));
        CaptureWriter writer;
        writer.beforePauseAnswerForTesting = holdFirstAnswer;
        CHECK(writer.start(file, 48000, 1, 480, &mirror, 24));
        const std::vector<float> samples = makeSignal(4800, 1);
        CHECK(writer.enqueue(samples.data(), 1000));
        // The first answer is late: the pause says so, with the counts so far.
        const CaptureFlushResult late = writer.flushForPause(100);
        CHECK(!late.flushed);
        CHECK(late.fileFrameCount == 1000);
        CHECK(late.mirrorFrameCount == 1000);
        // It then arrives during the next pause, whose answer must cover the
        // frames recorded since.
        CHECK(writer.enqueue(samples.data(), 700));
        std::thread release([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            gHoldFirstAnswer.store(false);
        });
        const CaptureFlushResult second = writer.flushForPause(5000);
        release.join();
        CHECK(second.flushed);
        CHECK(gAnswers.load() == 2);
        CHECK(second.fileFrameCount == 1700);
        CHECK(second.mirrorFrameCount == 1700);
        CHECK(readFile(path("pause.wav")).size() == 1700 * 3);
        writer.stop();
        // Nobody answers after the end.
        CHECK(!writer.flushForPause(1000).flushed);
        CHECK(mirror.finish(false));
        fclose(file);
        StudioOpusInfo info{};
        CHECK(studioCountOpusFrames(path("pause.opus").c_str(), &info) ==
              studioCodecOk);
        CHECK(info.playableFrames == 1700);
    }

    void testLiveFailures()
    {
        const std::vector<float> samples = makeSignal(48000, 1);
        for (const unsigned int mirrorFormat :
             {captureMirrorFlac, captureMirrorOpus})
        {
            for (const StudioFileOperation operation :
                 {studioFileWrite, studioFileFlush})
            {
                // The mirror's disk fails: it is dropped, the WAV goes on.
                FILE *file = openStudioFile(path("fail.wav"), "wb+");
                CaptureMirror mirror;
                CHECK(mirror.prepare(path("fail.mirror"),
                                     makeFormat(24, mirrorFormat), 48000, 1));
                gFaultOperation = operation;
                gFaultError = ENOSPC;
                gFaultAfter = 0;
                studioFileFaultForTesting = injectFault;
                CaptureWriter writer;
                CHECK(writer.start(file, 48000, 1, 480, &mirror, 24));
                CHECK(writer.enqueue(samples.data(), 48000));
                const CaptureFlushResult paused = writer.flushForPause(5000);
                CHECK(paused.flushed);
                CHECK(paused.fileFrameCount == 48000);
                CHECK(paused.mirrorFrameCount == 0);
                CHECK(writer.enqueue(samples.data(), 100));
                writer.stop();
                studioFileFaultForTesting = nullptr;
                CHECK(!writer.stats().failed);
                CHECK(writer.stats().frameCount == 48100);
                CHECK(!mirror.active());
                CHECK(mirror.failed());
                CHECK(!exists(path("fail.mirror")));
                fclose(file);
            }
        }
        // The WAV itself cannot be written.
        writeFile(path("readonly.wav"), {0});
        FILE *file = openStudioFile(path("readonly.wav"), "rb");
        CaptureWriter writer;
        CHECK(writer.start(file, 48000, 1, 480, nullptr, 24));
        CHECK(writer.enqueue(samples.data(), 48000));
        waitFor([&] { return writer.stats().failed; });
        CHECK(!writer.flushForPause(5000).flushed);
        writer.stop();
        fclose(file);
    }

    // Studio codecs run on worker isolates, several at once.
    void testParallelUse()
    {
        writeWav(path("in.wav"), makeSignal(48000, 2), 2, 24);
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
        {
            threads.emplace_back([i] {
                const std::string out =
                    path("parallel" + std::to_string(i) + ".opus");
                CHECK(studioEncodeWavToOpus(path("in.wav").c_str(),
                                            out.c_str(),
                                            128000) == studioCodecOk);
                StudioOpusInfo info{};
                CHECK(decodeOpus(out, &info).size() == 96000);
            });
        }
        for (std::thread &thread : threads)
            thread.join();
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    gDir = argv[1];
    const auto run = [](const char *name, const std::function<void()> &test) {
        test();
        std::cout << "  ok " << name << std::endl;
    };
    run("quantizer", testQuantizer);
    run("levels", testLevelsAreAfterGainAndBeforeClipping);
    run("format validation", testFormatValidation);
    run("native channels", testNativeChannels);
    run("wav files", testWavFiles);
    run("live flac", testLiveFlac);
    run("live opus", testLiveOpus);
    run("standalone encoders", testStandaloneEncoders);
    run("errors", testErrors);
    run("malformed opus", testMalformedOpus);
    run("timed flush flac", [] { testTimedFlush(captureMirrorFlac); });
    run("timed flush opus", [] { testTimedFlush(captureMirrorOpus); });
    run("flush while draining silence", testFlushWhileDrainingSilence);
    run("pause barrier", testPauseBarrier);
    run("live failures", testLiveFailures);
    run("parallel use", testParallelUse);
    std::cout << "studio_codecs_test: PASS" << std::endl;
    return 0;
}
