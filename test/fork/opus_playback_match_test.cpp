// Ogg Opus playback (WavStream, through mb_ogg.cpp) must give the samples that
// OpusFileDecoder, which Studio's offline export reads takes with, gives.
//
// packets: a packet can hold up to 120 ms. mb_ogg.cpp had room for 60 ms, so
// every longer packet failed to decode and was dropped without an error.
//
// gain: the OpusHead's output gain (RFC 7845, 5.1) was not applied, so a file
// with one played at another level than it was exported at.
//
//   ./test/fork/run_opus_playback_match_test.sh [--asan|--tsan]

#include "soloud.h"
#include "soloud_wav.h"
#include "soloud_wavstream.h"

#include "capture/opus_file_decoder.h"
#include "native_audio_decoder.h"

#include <ogg/ogg.h>
#include <opus.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// soloud_wav.cpp's fallback for formats this test does not load.
DecodedAudioData NativeAudioDecoder::decodeFile(const char *)
{
    DecodedAudioData result;
    result.errorMessage = "not linked in this test";
    return result;
}

DecodedAudioData NativeAudioDecoder::decodeMemory(const unsigned char *, size_t)
{
    DecodedAudioData result;
    result.errorMessage = "not linked in this test";
    return result;
}

namespace
{
    constexpr int rate = 48000;
    constexpr unsigned int block = 512;
    // Of samples up to 1.0: far below what 24-bit audio can hold.
    constexpr double tolerance = 1e-6;

    int checks = 0;
    int failures = 0;

    void check(bool ok, const std::string &what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    void require(bool ok, const char *what)
    {
        if (!ok)
        {
            std::printf("FAIL: %s\n", what);
            std::exit(1);
        }
    }

    using Bytes = std::vector<unsigned char>;
    using Samples = std::vector<float>; // interleaved

    void putLe(Bytes &out, uint32_t value, int bytes)
    {
        for (int i = 0; i < bytes; i++)
            out.push_back(static_cast<unsigned char>(value >> (8 * i)));
    }

    // Low enough that no gain in this test takes it past 1.0.
    float tone(int channel, int64_t frame)
    {
        return 0.12f * static_cast<float>(std::sin(
                           2 * M_PI * (220.0 + 110.0 * channel) *
                           static_cast<double>(frame) / rate));
    }

    // An Ogg Opus file of [frames] frames of a tone, its packets as long as
    // [packetFrames] says, over and over. [gain] is the OpusHead's, in 1/256 dB.
    void writeOpusFile(const std::string &path, int channels, int64_t frames,
                       const std::vector<int> &packetFrames, int gain)
    {
        int error = OPUS_OK;
        OpusEncoder *encoder = opus_encoder_create(
            rate, channels, OPUS_APPLICATION_AUDIO, &error);
        require(error == OPUS_OK, "opus_encoder_create");
        opus_int32 preSkip = 0;
        opus_encoder_ctl(encoder, OPUS_GET_LOOKAHEAD(&preSkip));

        FILE *file = fopen(path.c_str(), "wb");
        require(file != nullptr, "fopen for writing");
        ogg_stream_state stream;
        ogg_stream_init(&stream, 77);
        ogg_int64_t packetNo = 0;
        // Each packet gets its own page.
        const auto put = [&](unsigned char *data, long bytes, int64_t granule,
                             bool last) {
            ogg_packet packet = {};
            packet.packet = data;
            packet.bytes = bytes;
            packet.b_o_s = packetNo == 0;
            packet.e_o_s = last;
            packet.granulepos = granule;
            packet.packetno = packetNo++;
            ogg_stream_packetin(&stream, &packet);
            ogg_page page;
            while (ogg_stream_flush(&stream, &page) != 0)
            {
                fwrite(page.header, 1, static_cast<size_t>(page.header_len), file);
                fwrite(page.body, 1, static_cast<size_t>(page.body_len), file);
            }
        };

        Bytes head = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1,
                      static_cast<unsigned char>(channels)};
        putLe(head, static_cast<uint32_t>(preSkip), 2);
        putLe(head, rate, 4);
        putLe(head, static_cast<uint32_t>(gain) & 0xffff, 2);
        head.push_back(0); // channel mapping family
        put(head.data(), static_cast<long>(head.size()), 0, false);
        Bytes tags = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};
        putLe(tags, 0, 4); // vendor
        putLe(tags, 0, 4); // comments
        put(tags.data(), static_cast<long>(tags.size()), 0, false);

        const int64_t total = frames + preSkip;
        int64_t done = 0;
        for (size_t i = 0; done < total; i++)
        {
            const int count = packetFrames[i % packetFrames.size()];
            Samples pcm(static_cast<size_t>(count * channels));
            for (int frame = 0; frame < count; frame++)
                for (int channel = 0; channel < channels; channel++)
                    pcm[static_cast<size_t>(frame * channels + channel)] =
                        tone(channel, done + frame);
            Bytes packet(16000);
            const int bytes =
                opus_encode_float(encoder, pcm.data(), count, packet.data(),
                                  static_cast<opus_int32>(packet.size()));
            require(bytes > 0, "opus_encode_float");
            require(opus_packet_get_nb_samples(packet.data(), bytes, rate) == count,
                    "the packet is as long as the test asks for");
            done += count;
            put(packet.data(), bytes, std::min(done, total), done >= total);
        }
        ogg_stream_clear(&stream);
        opus_encoder_destroy(encoder);
        require(fclose(file) == 0, "fclose");
    }

    // What the offline export gets.
    Samples decodeOffline(const std::string &path, const std::string &what)
    {
        OpusFileDecoder decoder;
        StudioOpusInfo info{};
        check(decoder.open(path, &info) == studioCodecOk,
              what + ": OpusFileDecoder opens it");
        Samples out;
        Samples buffer(1000 * std::max(1u, static_cast<unsigned>(info.channels)));
        uint32_t got = 0;
        do
        {
            const StudioCodecResult result =
                decoder.read(buffer.data(), 1000, &got);
            check(result == studioCodecOk, what + ": OpusFileDecoder reads it");
            if (result != studioCodecOk)
                break;
            out.insert(out.end(), buffer.begin(),
                       buffer.begin() + got * info.channels);
        } while (got > 0);
        return out;
    }

    Samples readVoice(SoLoud::AudioSourceInstance &voice, unsigned int channels)
    {
        Samples out;
        std::vector<float> planes(block * channels);
        for (int i = 0; i < 100000 && !voice.hasEnded(); i++)
        {
            const unsigned int got = voice.getAudio(planes.data(), block, block);
            for (unsigned int frame = 0; frame < got; frame++)
                for (unsigned int channel = 0; channel < channels; channel++)
                    out.push_back(planes[channel * block + frame]);
        }
        return out;
    }

    // [actual] must be [expected] from its sample [from] on.
    void checkSame(const Samples &actual, const Samples &expected, size_t from,
                   const std::string &what)
    {
        const size_t count = expected.size() - std::min(from, expected.size());
        check(actual.size() == count,
              what + ": " + std::to_string(count) + " samples, not " +
                  std::to_string(actual.size()));
        double worst = 0;
        for (size_t i = 0; i < std::min(count, actual.size()); i++)
            worst = std::max(worst, std::fabs(static_cast<double>(actual[i]) -
                                              expected[from + i]));
        check(worst <= tolerance,
              what + ": differs by up to " + std::to_string(worst));
    }

    // The RMS of the first channel, without the first and last 0.1 s.
    double level(const Samples &samples, int channels)
    {
        double sum = 0;
        size_t count = 0;
        const size_t edge = static_cast<size_t>(rate / 10 * channels);
        for (size_t i = edge; i + edge < samples.size(); i += channels)
        {
            sum += static_cast<double>(samples[i]) * samples[i];
            ++count;
        }
        return count == 0 ? 0 : std::sqrt(sum / static_cast<double>(count));
    }

    // The mixer's stereo output for [frames] frames, at unity gain. With
    // [seekTo], after playing a little and then seeking there.
    Samples mixVoice(SoLoud::WavStream &source, int64_t frames, int64_t seekTo,
                     const std::string &what)
    {
        SoLoud::Soloud engine;
        require(engine.init(0, SoLoud::Soloud::NULLDRIVER, rate, block, 2) ==
                    SoLoud::SO_NO_ERROR,
                "Soloud::init");
        engine.setPostClipScaler(1.0f);
        // Copies the samples. The default, linear, gives them one frame later.
        engine.setMainResampler(SoLoud::Soloud::RESAMPLER_POINT);
        const SoLoud::handle voice = engine.play(source, 1.0f, 0.0f, true);
        engine.setPanAbsolute(voice, 1.0f, 1.0f);
        engine.setPause(voice, false);
        std::vector<float> buffer(block * 2);
        if (seekTo > 0)
        {
            for (int i = 0; i < 10; i++)
                engine.mix(buffer.data(), block);
            check(engine.seek(voice, static_cast<double>(seekTo) / rate) ==
                      SoLoud::SO_NO_ERROR,
                  what + ": the mixer seeks");
        }
        Samples out;
        while (static_cast<int64_t>(out.size()) < frames * 2)
        {
            engine.mix(buffer.data(), block);
            out.insert(out.end(), buffer.begin(), buffer.end());
        }
        out.resize(static_cast<size_t>(frames * 2));
        engine.stopAll();
        engine.deinit();
        return out;
    }

    // The mixer's output is in place and at the level of [expected]. Its first
    // frames are left out: the mixer ramps a voice in after a start or a seek.
    void checkMix(const Samples &mixed, const Samples &expected, int channels,
                  int64_t from, const std::string &what)
    {
        double worst = 0;
        for (size_t frame = 4 * block; frame < mixed.size() / 2; frame++)
            for (int channel = 0; channel < 2; channel++)
            {
                const size_t at = (static_cast<size_t>(from) + frame) *
                                      static_cast<size_t>(channels) +
                                  static_cast<size_t>(channels == 2 ? channel : 0);
                worst = std::max(
                    worst, std::fabs(static_cast<double>(
                                         mixed[frame * 2 + channel]) -
                                     expected[at]));
            }
        check(worst <= tolerance, what + ": the mixer's output differs by up to " +
                                      std::to_string(worst));
    }

    // Playback in every form against the offline decoder's samples, which it
    // returns.
    Samples checkFile(const std::string &path, int channels, int64_t frames,
                      const std::string &what)
    {
        const Samples expected = decodeOffline(path, what);
        check(expected.size() == static_cast<size_t>(frames * channels),
              what + ": OpusFileDecoder gives " + std::to_string(frames) +
                  " frames, not " +
                  std::to_string(expected.size() / channels));
        check(level(expected, channels) > 0.005, what + ": it is not silent");
        if (expected.size() != static_cast<size_t>(frames * channels))
            return expected;

        SoLoud::WavStream source;
        check(source.load(path.c_str()) == SoLoud::SO_NO_ERROR,
              what + ": WavStream loads it");
        check(source.mChannels == static_cast<unsigned int>(channels) &&
                  source.mSampleCount == static_cast<uint64_t>(frames),
              what + ": WavStream reports its channels and length");
        SoLoud::AudioSourceInstance *voice = source.createInstance();
        voice->init(source, 0);
        const auto channelCount = static_cast<unsigned int>(channels);
        checkSame(readVoice(*voice, channelCount), expected, 0, what + ", played");
        check(voice->rewind() == SoLoud::SO_NO_ERROR, what + ": rewinds");
        checkSame(readVoice(*voice, channelCount), expected, 0, what + ", replayed");
        // Forwards, backwards, and inside a packet.
        for (const int64_t target : {frames / 2, frames / 4 + 123})
        {
            std::vector<float> scratch(block * 2);
            check(voice->seek(static_cast<double>(target) / rate, scratch.data(),
                              static_cast<unsigned int>(scratch.size())) ==
                      SoLoud::SO_NO_ERROR,
                  what + ": seeks");
            checkSame(readVoice(*voice, channelCount), expected,
                      static_cast<size_t>(target * channels),
                      what + ", from frame " + std::to_string(target));
        }
        delete voice;

        checkMix(mixVoice(source, frames, 0, what), expected, channels, 0,
                 what + ", mixed");
        checkMix(mixVoice(source, frames - frames / 2, frames / 2, what), expected,
                 channels, frames / 2, what + ", mixed after a seek");

        // Loaded into memory, the same decoder fills Wav's buffer.
        SoLoud::Wav loaded;
        check(loaded.load(path.c_str()) == SoLoud::SO_NO_ERROR,
              what + ": Wav loads it");
        Samples memory;
        for (unsigned int frame = 0; frame < loaded.mSampleCount; frame++)
            for (unsigned int channel = 0; channel < loaded.mChannels; channel++)
                memory.push_back(loaded.mData[channel * loaded.mSampleCount + frame]);
        checkSame(memory, expected, 0, what + ", in memory");
        return expected;
    }

    void testPackets(const std::string &path)
    {
        const int64_t frames = 2 * rate + 1234; // ends inside a packet
        for (const int channels : {1, 2})
        {
            const std::string name = channels == 1 ? "mono, " : "stereo, ";
            for (const int count : {960, 2880, 3840, 4800, 5760})
            {
                writeOpusFile(path, channels, frames, {count}, 0);
                checkFile(path, channels, frames,
                          name + std::to_string(count / 48) + " ms packets");
            }
            writeOpusFile(path, channels, frames, {960, 5760, 3840, 2880, 4800}, 0);
            checkFile(path, channels, frames, name + "packets of 20 to 120 ms");
        }
    }

    void testGain(const std::string &path)
    {
        const int64_t frames = 2 * rate + 1234;
        for (const int channels : {1, 2})
        {
            writeOpusFile(path, channels, frames, {960}, 0);
            const double plain = level(
                decodeOffline(path, "no gain"), channels);
            // In 1/256 dB. -1 has both of its bytes set, so a gain read as
            // unsigned would be +256 dB.
            for (const int gain : {1536, 777, -1, -1536, -5120})
            {
                const std::string what =
                    std::string(channels == 1 ? "mono" : "stereo") + ", gain " +
                    std::to_string(gain) + "/256 dB";
                writeOpusFile(path, channels, frames, {960}, gain);
                const Samples samples = checkFile(path, channels, frames, what);
                const double db = 20 * std::log10(level(samples, channels) / plain);
                check(std::fabs(db - gain / 256.0) < 0.01,
                      what + ": the level changes by " + std::to_string(db) + " dB");
            }
        }
    }
}

int main(int argc, char **argv)
{
    require(argc == 2, "usage: opus_playback_match_test <folder>");
    const std::string path = std::string(argv[1]) + "/test.opus";
    testPackets(path);
    testGain(path);
    std::printf("opus_playback_match_test: %d checks, %d failures\n", checks,
                failures);
    return failures == 0 ? 0 : 1;
}
