// WAV files past the 32-bit limits, as real files on disk: what the capture
// code writes and reads back (RIFF, RF64, a change to RF64 that was cut short,
// takes with the older 44-byte header), and WavStream playing them from disk
// with and without its read-ahead, past 2 GiB, 4 GiB, 2^31 and 2^32 frames.
// The files are sparse: up to 17 GB long, with only a few hundred KB of them
// on the disk. Built and run by run_large_wav_test.sh.
#include "capture/pcm24.h"
#include "capture/wav_file.h"
#include "soloud.h"
#include "soloud_wavstream.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SANITIZED 1
#endif
#if !defined(SANITIZED)
#define SANITIZED 0
#endif

#define CHECK(condition)                                              \
    do                                                                \
    {                                                                 \
        if (!(condition))                                             \
        {                                                             \
            std::cerr << __FILE__ << ":" << __LINE__                  \
                      << ": failed: " #condition << std::endl;        \
            std::_Exit(1);                                            \
        }                                                             \
    } while (false)

namespace
{
    constexpr uint64_t kGiB = uint64_t(1) << 30;
    // A power of two, so that every frame's time in seconds is exact.
    constexpr unsigned int kRate = 65536;
    // Sound is written this many frames to each side of a place that matters;
    // the rest of a file is a hole.
    constexpr uint64_t kBand = 6000;

    std::string gDir;

    std::string path(const char *name) { return gDir + "/" + name; }

    // Never 0, and different for frames that are near each other.
    int32_t sampleAt(uint64_t frame, unsigned int channel)
    {
        const auto level = static_cast<int32_t>(
            1 + (frame * 7919 + channel * 104729) % 8000000);
        return (frame & 1) != 0 ? -level : level;
    }

    std::vector<uint8_t> frameBytes(uint64_t first, uint64_t count,
                                    unsigned int channels, unsigned int bits)
    {
        std::vector<uint8_t> bytes(count * channels * (bits / 8));
        uint8_t *at = bytes.data();
        for (uint64_t frame = first; frame < first + count; ++frame)
        {
            for (unsigned int c = 0; c < channels; ++c, at += bits / 8)
            {
                const int32_t sample = sampleAt(frame, c);
                if (bits == 24)
                {
                    packPcm24(sample, at);
                }
                else
                {
                    const float value = static_cast<float>(sample) / 8388608.0f;
                    memcpy(at, &value, 4);
                }
            }
        }
        return bytes;
    }

    struct Wav
    {
        std::string name;
        uint64_t frames;
        unsigned int channels;
        unsigned int bits;
        uint32_t headerBytes = captureWavHeaderBytes;
        // Frames with sound around them; the first and last always have it.
        std::vector<uint64_t> places = {};

        uint64_t blockAlign() const { return channels * (bits / 8); }
        uint64_t dataBytes() const { return frames * blockAlign(); }
        // The frame that byte [offset] of the file is in.
        uint64_t frameAtByte(uint64_t offset) const
        {
            return (offset - headerBytes) / blockAlign();
        }
    };

    // The older 44-byte header, sizes not filled in.
    void writeLegacyHeader(FILE *file, unsigned int channels, unsigned int bits)
    {
        FILE *made = tmpfile();
        CHECK(made != nullptr);
        CHECK(writeCaptureWavHeader(made, kRate, channels, bits));
        uint8_t header[captureWavHeaderBytes];
        rewind(made);
        CHECK(fread(header, 1, sizeof(header), made) == sizeof(header));
        fclose(made);
        header[4] = legacyCaptureWavHeaderBytes - 8;
        CHECK(fwrite(header, 1, 12, file) == 12);
        CHECK(fwrite(header + 48, 1, 32, file) == 32);
    }

    // A take as the writer leaves it before finalizeCaptureWav().
    FILE *recordSparse(const Wav &wav)
    {
        remove(wav.name.c_str());
        FILE *file = fopen(wav.name.c_str(), "wb+");
        CHECK(file != nullptr);
        if (wav.headerBytes == captureWavHeaderBytes)
            CHECK(writeCaptureWavHeader(file, kRate, wav.channels, wav.bits));
        else
            writeLegacyHeader(file, wav.channels, wav.bits);
        CHECK(fflush(file) == 0);
        const int descriptor = fileno(file);
        CHECK(ftruncate(descriptor, static_cast<off_t>(
                                        wav.headerBytes + wav.dataBytes())) == 0);
        std::vector<uint64_t> places = wav.places;
        places.push_back(0);
        places.push_back(wav.frames);
        for (const uint64_t place : places)
        {
            const uint64_t first = place > kBand ? place - kBand : 0;
            const uint64_t last = std::min(place + kBand, wav.frames);
            const std::vector<uint8_t> bytes =
                frameBytes(first, last - first, wav.channels, wav.bits);
            CHECK(pwrite(descriptor, bytes.data(), bytes.size(),
                         static_cast<off_t>(wav.headerBytes +
                                            first * wav.blockAlign())) ==
                  static_cast<ssize_t>(bytes.size()));
        }
        struct stat info{};
        CHECK(fstat(descriptor, &info) == 0);
        // The file system must support holes, or this test fills the disk.
        CHECK(static_cast<uint64_t>(info.st_blocks) * 512 < 64 * 1024 * 1024);
        return file;
    }

    void writeTake(const Wav &wav)
    {
        FILE *file = recordSparse(wav);
        CHECK(finalizeCaptureWav(file, wav.dataBytes(), wav.frames));
        CHECK(fclose(file) == 0);
    }

    std::vector<uint8_t> readHeader(const std::string &name)
    {
        std::vector<uint8_t> header(captureWavHeaderBytes);
        FILE *file = fopen(name.c_str(), "rb");
        CHECK(file != nullptr);
        CHECK(fread(header.data(), 1, header.size(), file) == header.size());
        fclose(file);
        return header;
    }

    uint64_t fileSize(const std::string &name)
    {
        struct stat info{};
        CHECK(stat(name.c_str(), &info) == 0);
        return static_cast<uint64_t>(info.st_size);
    }

    uint64_t number(const uint8_t *bytes, int count)
    {
        uint64_t value = 0;
        for (int i = count - 1; i >= 0; --i)
            value = value << 8 | bytes[i];
        return value;
    }

    bool isTag(const std::vector<uint8_t> &bytes, size_t at, const char *tag)
    {
        return memcmp(&bytes[at], tag, 4) == 0;
    }

    void put(std::vector<uint8_t> &bytes, size_t at, uint64_t value, int count)
    {
        for (int i = 0; i < count; ++i)
            bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
    }

    // That CaptureWavReader sees every frame. [toTheEnd] reads all of them, 4
    // GB and more; without it only the sound at the start is read.
    void checkReader(const Wav &wav, bool toTheEnd)
    {
        CaptureWavReader reader;
        CHECK(reader.open(wav.name) == studioCodecOk);
        CHECK(reader.frameCount() == wav.frames);
        CHECK(reader.channels() == wav.channels);
        CHECK(reader.sampleRate() == kRate);
        std::vector<int32_t> samples(size_t(1 << 20) * wav.channels);
        uint64_t at = 0;
        while (toTheEnd || at < std::min(kBand, wav.frames))
        {
            const uint32_t most = toTheEnd ? 1 << 20 : 1000;
            uint32_t count = 0;
            CHECK(reader.read(samples.data(), most, &count) == studioCodecOk);
            if (count == 0)
                break;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint64_t frame = at + i;
                if (frame >= kBand && frame + kBand < wav.frames)
                    continue;
                for (unsigned int c = 0; c < wav.channels; ++c)
                    CHECK(samples[size_t(i) * wav.channels + c] ==
                          sampleAt(frame, c));
            }
            at += count;
        }
        if (toTheEnd)
            CHECK(at == wav.frames);
    }

    void checkRiff(const Wav &wav)
    {
        const std::vector<uint8_t> header = readHeader(wav.name);
        const uint64_t pad = wav.dataBytes() & 1;
        CHECK(isTag(header, 0, "RIFF") && isTag(header, 8, "WAVE"));
        CHECK(number(&header[4], 4) == wav.dataBytes() + pad + 72);
        CHECK(isTag(header, 12, "JUNK") && number(&header[16], 4) == 28);
        for (size_t i = 20; i < 48; ++i)
            CHECK(header[i] == 0);
        CHECK(isTag(header, 48, "fmt ") && number(&header[52], 4) == 16);
        CHECK(isTag(header, 72, "data"));
        CHECK(number(&header[76], 4) == wav.dataBytes());
        CHECK(fileSize(wav.name) == 80 + wav.dataBytes() + pad);
    }

    void checkRf64(const Wav &wav)
    {
        const std::vector<uint8_t> header = readHeader(wav.name);
        const uint64_t pad = wav.dataBytes() & 1;
        CHECK(isTag(header, 0, "RF64") && isTag(header, 8, "WAVE"));
        CHECK(number(&header[4], 4) == UINT32_MAX);
        CHECK(isTag(header, 12, "ds64") && number(&header[16], 4) == 28);
        CHECK(number(&header[20], 8) == wav.dataBytes() + pad + 72);
        CHECK(number(&header[28], 8) == wav.dataBytes());
        CHECK(number(&header[36], 8) == wav.frames);
        CHECK(number(&header[44], 4) == 0);
        CHECK(isTag(header, 48, "fmt ") && number(&header[52], 4) == 16);
        CHECK(isTag(header, 72, "data"));
        CHECK(number(&header[76], 4) == UINT32_MAX);
        CHECK(fileSize(wav.name) == 80 + wav.dataBytes() + pad);
    }

    void testThreshold()
    {
        CHECK(!captureWavNeedsRf64(0));
        CHECK(!captureWavNeedsRf64(0xFFFFFFB6)); // RIFF size 0xFFFFFFFE.
        CHECK(captureWavNeedsRf64(0xFFFFFFB7));  // Its pad byte is too much.
        CHECK(captureWavNeedsRf64(0xFFFFFFB8));
        CHECK(captureWavNeedsRf64(0xFFFFFFD0));
        CHECK(captureWavNeedsRf64(UINT32_MAX));
        CHECK(captureWavNeedsRf64(uint64_t(UINT32_MAX) + 1));
    }

    void testHeaders()
    {
        const std::string name = path("take.wav");
        // Short takes, with an even and an odd number of data bytes.
        for (const uint64_t frames : {0, 1, 2, 20000, 20001})
        {
            for (const unsigned int bits : {24u, 32u})
            {
                const Wav wav{name, frames, 1, bits};
                writeTake(wav);
                checkRiff(wav);
                checkReader(wav, true);
            }
        }
        // The longest float take that is still RIFF, and the ones after it
        // whose data size would fit in 32 bits but whose RIFF size does not.
        const Wav longest{name, 0xFFFFFFB4 / 4, 1, 32};
        writeTake(longest);
        checkRiff(longest);
        checkReader(longest, false);
        for (const uint64_t bytes : {0xFFFFFFB8, 0xFFFFFFD0, 0xFFFFFFFC})
        {
            const Wav wav{name, bytes / 4, 1, 32};
            writeTake(wav);
            checkRf64(wav);
            checkReader(wav, false);
        }
        // Past 4 GiB: without and with a pad byte.
        const uint64_t frames = 4 * kGiB / 3 + 100000;
        for (const uint64_t count : {frames + (frames & 1), frames | 1})
        {
            const Wav wav{name, count, 1, 24};
            writeTake(wav);
            checkRf64(wav);
            checkReader(wav, !SANITIZED && (count & 1) != 0);
        }
        // More than 2^32 frames.
        const Wav frames33{name, 4 * kGiB + 200001, 1, 24};
        writeTake(frames33);
        checkRf64(frames33);
        checkReader(frames33, false);
        remove(name.c_str());
    }

    // A file whose writes are counted, and which stops writing after some of
    // them: the app dying there (the rest is never written), or the disk
    // refusing (the rest fails).
    struct CutFile
    {
        int descriptor = -1;
        int64_t position = 0;
        int writesLeft = 1000;
        bool fails = false;
        std::vector<int64_t> writtenAt;
    };

    ssize_t cutWrite(CutFile &file, const char *data, size_t size)
    {
        if (file.writesLeft == 0 && file.fails)
        {
            errno = ENOSPC;
            return -1;
        }
        if (file.writesLeft > 0)
        {
            --file.writesLeft;
            file.writtenAt.push_back(file.position);
            CHECK(pwrite(file.descriptor, data, size, file.position) ==
                  static_cast<ssize_t>(size));
        }
        file.position += static_cast<int64_t>(size);
        return static_cast<ssize_t>(size);
    }

    int64_t cutSeek(CutFile &file, int64_t offset, int origin)
    {
        if (origin == SEEK_CUR)
        {
            offset += file.position;
        }
        else if (origin == SEEK_END)
        {
            struct stat info{};
            CHECK(fstat(file.descriptor, &info) == 0);
            offset += info.st_size;
        }
        file.position = offset;
        return offset;
    }

#if defined(__APPLE__)
    FILE *openCutFile(CutFile &file)
    {
        return funopen(
            &file, nullptr,
            [](void *cookie, const char *data, int size) {
                return static_cast<int>(
                    cutWrite(*static_cast<CutFile *>(cookie), data,
                             static_cast<size_t>(size)));
            },
            [](void *cookie, fpos_t offset, int origin) -> fpos_t {
                return cutSeek(*static_cast<CutFile *>(cookie), offset, origin);
            },
            nullptr);
    }
#else
    FILE *openCutFile(CutFile &file)
    {
        cookie_io_functions_t functions{};
        functions.write = [](void *cookie, const char *data, size_t size) {
            const ssize_t written =
                cutWrite(*static_cast<CutFile *>(cookie), data, size);
            return written < 0 ? 0 : written;
        };
        functions.seek = [](void *cookie, off64_t *offset, int origin) {
            *offset = cutSeek(*static_cast<CutFile *>(cookie), *offset, origin);
            return 0;
        };
        return fopencookie(&file, "w", functions);
    }
#endif

    // Where the change to RF64 may be cut short inside one of its writes.
    struct HalfWrite
    {
        const char *name;
        int stage; // Whole writes before it.
        size_t at;
        size_t size;
    };

    // Cuts each write of the change to RF64 short after every byte, on a take
    // past 4 GiB. Every state has to read back in full.
    void testHalfWrites()
    {
        const std::string name = path("half.wav");
        for (const uint64_t odd : {0, 1})
        {
            const uint64_t frames = ((4 * kGiB / 3 + 100000) & ~uint64_t(1)) | odd;
            const Wav wav{name, frames, 1, 24};
            const uint64_t padded = 80 + wav.dataBytes() + (wav.dataBytes() & 1);
            fclose(recordSparse(wav));
            CHECK(truncate(name.c_str(), static_cast<off_t>(padded)) == 0);
            const std::vector<uint8_t> start = readHeader(name);
            writeTake(wav);
            const std::vector<uint8_t> done = readHeader(name);
            const int descriptor = ::open(name.c_str(), O_WRONLY);
            CHECK(descriptor >= 0);
            const HalfWrite writes[] = {{"ds64", 0, 12, 36},
                                        {"sentinel", 1, 76, 4},
                                        {"RF64", 2, 0, 8}};
            std::vector<uint8_t> header = start;
            for (const HalfWrite &write : writes)
            {
                for (size_t count = 1; count <= write.size; ++count)
                {
                    std::copy_n(&done[write.at], count, &header[write.at]);
                    CHECK(pwrite(descriptor, header.data(), 80, 0) == 80);
                    if (write.at == 76 && count < 4)
                        CHECK(number(&header[76], 4) ==
                              (uint64_t(1) << (8 * count)) - 1);
                    checkReader(wav, false);
                }
            }
            CHECK(header == done);

            // A power cut that kept a later write and lost all or part of the
            // ones before it.
            for (size_t tag = 0; tag <= 4; ++tag)
            {
                for (size_t size = 0; size <= 4; ++size)
                {
                    header = start;
                    std::copy_n(&done[0], 8, &header[0]);
                    std::copy_n(&done[12], tag, &header[12]);
                    if (tag == 4)
                        header = done;
                    std::copy_n(&start[76], 4, &header[76]);
                    std::copy_n(&done[76], size, &header[76]);
                    CHECK(pwrite(descriptor, header.data(), 80, 0) == 80);
                    checkReader(wav, false);
                }
            }
            CHECK(::close(descriptor) == 0);
        }

        // The sizes of an ordinary take, cut short the same way. 85 frames are
        // 0xFF bytes: a finished size that looks like half of 0xFFFFFFFF.
        for (const uint64_t frames : {85, 21845, 30001})
        {
            const Wav wav{name, frames, 1, 24};
            fclose(recordSparse(wav));
            const std::vector<uint8_t> start = readHeader(name);
            writeTake(wav);
            const std::vector<uint8_t> done = readHeader(name);
            const int descriptor = ::open(name.c_str(), O_WRONLY);
            CHECK(descriptor >= 0);
            std::vector<uint8_t> header = start;
            for (const size_t at : {76, 77, 78, 79, 4, 5, 6, 7})
            {
                header[at] = done[at];
                CHECK(pwrite(descriptor, header.data(), 80, 0) == 80);
                checkReader(wav, true);
            }
            CHECK(header == done);
            // Finished sizes hold even with something after the audio.
            CHECK(pwrite(descriptor, "LIST\2\0\0\0ab", 10,
                         static_cast<off_t>(fileSize(name))) == 10);
            checkReader(wav, true);
            CHECK(::close(descriptor) == 0);
        }
        remove(name.c_str());
    }

    // Cuts the change to RF64 short after each of its writes. Every state has
    // to read back in full.
    void testInterruptedPromotion()
    {
        const uint64_t frames = 4 * kGiB / 3 + 100000;
        for (const uint64_t count : {frames + (frames & 1), frames | 1})
        {
            const Wav wav{path("cut.wav"), count, 1, 24};
            const int pad = static_cast<int>(wav.dataBytes() & 1);
            for (const bool fails : {false, true})
            {
                for (int writes = 0; writes <= pad + 3; ++writes)
                {
                    FILE *file = recordSparse(wav);
                    CutFile cut;
                    cut.descriptor = fileno(file);
                    cut.writesLeft = writes;
                    cut.fails = fails;
                    FILE *stream = openCutFile(cut);
                    CHECK(stream != nullptr);
                    const bool whole = writes == pad + 3;
                    CHECK(finalizeCaptureWav(stream, wav.dataBytes(),
                                             wav.frames) == (whole || !fails));
                    fclose(stream);
                    fclose(file);

                    std::vector<int64_t> order;
                    if (pad != 0)
                        order.push_back(
                            static_cast<int64_t>(80 + wav.dataBytes()));
                    order.insert(order.end(), {12, 76, 0});
                    order.resize(static_cast<size_t>(writes));
                    CHECK(cut.writtenAt == order);

                    const std::vector<uint8_t> header = readHeader(wav.name);
                    const int stage = writes - pad;
                    CHECK(isTag(header, 0, stage >= 3 ? "RF64" : "RIFF"));
                    CHECK(isTag(header, 12, stage >= 1 ? "ds64" : "JUNK"));
                    CHECK(number(&header[76], 4) ==
                          (stage >= 2 ? UINT32_MAX : 0));
                    checkReader(wav, false);
                }
            }
        }
        remove(path("cut.wav").c_str());
    }

    void testLegacyHeaders()
    {
        const std::string name = path("legacy.wav");
        // Finished and unfinished takes of the older format.
        for (const bool finished : {true, false})
        {
            for (const unsigned int bits : {24u, 32u})
            {
                const Wav wav{name, 20001, 2, bits, legacyCaptureWavHeaderBytes};
                FILE *file = recordSparse(wav);
                if (finished)
                {
                    std::vector<uint8_t> size(4);
                    put(size, 0, wav.dataBytes(), 4);
                    CHECK(pwrite(fileno(file), size.data(), 4, 40) == 4);
                    put(size, 0, wav.dataBytes() + 36, 4);
                    CHECK(pwrite(fileno(file), size.data(), 4, 4) == 4);
                }
                fclose(file);
                checkReader(wav, true);
            }
        }
        // Past 4 GiB: crashed (sizes as at the start), and finished by the
        // older code, which wrote the largest number that fits.
        const uint64_t frames = 4 * kGiB / 3 + 100001;
        for (const bool finished : {false, true})
        {
            const Wav wav{name, frames, 1, 24, legacyCaptureWavHeaderBytes};
            FILE *file = recordSparse(wav);
            if (finished)
            {
                const uint8_t largest[4] = {0xff, 0xff, 0xff, 0xff};
                CHECK(pwrite(fileno(file), largest, 4, 4) == 4);
                CHECK(pwrite(fileno(file), largest, 4, 40) == 4);
                // Its pad byte, if there is one, is not a frame.
                if ((wav.dataBytes() & 1) != 0)
                    CHECK(pwrite(fileno(file), "", 1,
                                 static_cast<off_t>(44 + wav.dataBytes())) == 1);
            }
            fclose(file);
            checkReader(wav, !SANITIZED && finished);
        }
        // The same crash with the header written now.
        const Wav crashed{name, frames, 1, 24};
        fclose(recordSparse(crashed));
        checkReader(crashed, false);
        remove(name.c_str());
    }

    void writeBytes(const std::string &name, const std::vector<uint8_t> &bytes)
    {
        FILE *file = fopen(name.c_str(), "wb");
        CHECK(file != nullptr);
        CHECK(fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size());
        fclose(file);
    }

    StudioCodecResult openResult(const std::string &name,
                                 const std::vector<uint8_t> &bytes)
    {
        writeBytes(name, bytes);
        CaptureWavReader reader;
        return reader.open(name);
    }

    // RF64 headers this code does not write itself, on a short file.
    void testRf64Variants()
    {
        const Wav wav{path("variant.wav"), 5001, 1, 24};
        fclose(recordSparse(wav));
        std::vector<uint8_t> bytes(80 + wav.dataBytes());
        FILE *file = fopen(wav.name.c_str(), "rb");
        CHECK(fread(bytes.data(), 1, bytes.size(), file) == bytes.size());
        fclose(file);
        const std::vector<uint8_t> unfinished = bytes;

        // Only the tag of a change to RF64 reached the disk, without or with
        // the data size.
        put(bytes, 0, 0x34364652, 4); // "RF64"
        put(bytes, 4, UINT32_MAX, 4);
        for (const uint32_t size : {0u, UINT32_MAX})
        {
            put(bytes, 76, size, 4);
            writeBytes(wav.name, bytes);
            checkReader(wav, true);
        }

        // Finished RF64, as another program may write it.
        memcpy(&bytes[12], "ds64", 4);
        put(bytes, 20, wav.dataBytes() + 1 + 72, 8);
        put(bytes, 28, wav.dataBytes(), 8);
        put(bytes, 36, wav.frames, 8);
        const std::vector<uint8_t> rf64 = bytes;
        writeBytes(wav.name, rf64);
        checkReader(wav, true);
        // What follows the audio is not audio.
        bytes.insert(bytes.end(), {0, 'L', 'I', 'S', 'T', 2, 0, 0, 0, 1, 2});
        writeBytes(wav.name, bytes);
        checkReader(wav, true);
        // A ds64 with a table, and another chunk before the format.
        bytes = rf64;
        put(bytes, 16, 28 + 12, 4);
        put(bytes, 44, 1, 4);
        const std::vector<uint8_t> more = {'b', 'i', 'g', '1', 9, 0, 0, 0,
                                           0,   0,   0,   0,   'L', 'I', 'S', 'T',
                                           1,   0,   0,   0,   7,   0};
        bytes.insert(bytes.begin() + 48, more.begin(), more.end());
        writeBytes(wav.name, bytes);
        checkReader(wav, true);
        // The data size may also be in its usual place.
        bytes = rf64;
        put(bytes, 76, wav.dataBytes(), 4);
        writeBytes(wav.name, bytes);
        checkReader(wav, true);

        // Damaged: more audio than the file has, half a frame, a short ds64,
        // no ds64 at all, ds64 not first.
        bytes = rf64;
        put(bytes, 28, wav.dataBytes() + 3, 8);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        put(bytes, 28, UINT64_MAX, 8);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        put(bytes, 28, wav.dataBytes() - 1, 8);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = rf64;
        put(bytes, 16, 24, 4);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = rf64;
        bytes.erase(bytes.begin() + 12, bytes.begin() + 48);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = rf64;
        bytes.insert(bytes.begin() + 12, {'L', 'I', 'S', 'T', 0, 0, 0, 0});
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = unfinished;
        bytes.resize(79);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);

        // Half a change to RF64 only counts in the header a take starts with.
        // RF64 with room for a ds64, but another chunk before the format, a
        // longer format, or other room.
        std::vector<uint8_t> room = unfinished;
        put(room, 0, 0x34364652, 4);
        put(room, 4, UINT32_MAX, 4);
        const std::vector<uint8_t> list = {'L', 'I', 'S', 'T', 0, 0, 0, 0};
        bytes = room;
        bytes.insert(bytes.begin() + 48, list.begin(), list.end());
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = room;
        put(bytes, 52, 18, 4);
        bytes.insert(bytes.begin() + 72, 2, 0);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        bytes = room;
        put(bytes, 16, 30, 4);
        bytes.insert(bytes.begin() + 48, 2, 0);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        // A data size that neither the start nor the change writes.
        bytes = room;
        put(bytes, 76, 300, 4);
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        // A change cut inside its last write, with or without the data size.
        for (const uint32_t riffSize : {0x48u, 0xFFu, 0xFFFFu, 0xFFFFFFu})
        {
            bytes = room;
            put(bytes, 4, riffSize, 4);
            for (const uint32_t size : {0u, 0xFFFFu, UINT32_MAX})
            {
                put(bytes, 76, size, 4);
                writeBytes(wav.name, bytes);
                checkReader(wav, true);
            }
        }
        // The same with only a part of the ds64 sizes, cut at every byte.
        for (size_t count = 0; count <= 28; ++count)
        {
            bytes = room;
            memcpy(&bytes[12], "ds64", 4);
            std::copy_n(&rf64[20], count, &bytes[20]);
            put(bytes, 76, UINT32_MAX, 4);
            writeBytes(wav.name, bytes);
            checkReader(wav, true);
        }
        // A whole data size that is not the file's: its end was lost.
        bytes = unfinished;
        put(bytes, 76, wav.dataBytes() + 3000, 4);
        writeBytes(wav.name, bytes);
        checkReader(wav, true);

        // One field that neither the start nor the change writes, in the
        // header as it starts, with only the RF64 tag, and with a ds64 begun.
        struct Field
        {
            size_t at;
            uint64_t value;
            size_t size;
        };
        const Field fields[] = {
            {4, 123, 4},             // RIFF size
            {4, 0, 4},
            {4, 0xFF00, 4},
            {4, 0xFFFFFFFE, 4},
            {16, 0, 4},              // size of the room
            {16, 27, 4},             // odd room size keeps offsets via padding
            {20, 1, 8},              // the room: where the sizes go
            {28, 3, 8},
            {36, 1, 8},
            {44, 1, 4},              // table length
            {44, 0x01000000, 4},
            {58, 0, 2},              // channels
            {58, 2, 2},
            {60, 0, 4},              // sample rate
            {60, kRate + 1, 4},
            {64, 0, 4},              // bytes a second
            {64, kRate * 3 + 1, 4},
            {68, 0, 2},              // bytes a frame
            {68, 4, 2},
            {76, 0xFF00, 4},         // data size
            {76, 0xFEFFFFFF, 4},
        };
        std::vector<uint8_t> begun = room;
        memcpy(&begun[12], "ds64", 4);
        for (const std::vector<uint8_t> &header : {unfinished, room, begun})
        {
            writeBytes(wav.name, header);
            checkReader(wav, true);
            for (const Field &field : fields)
            {
                // With another RIFF size it is a finished RIFF, whose size of
                // the audio counts.
                if (field.at == 4 && isTag(header, 0, "RIFF"))
                    continue;
                // With a data size in its ds64 it is a finished RF64.
                if (field.at == 28 && isTag(header, 12, "ds64"))
                    continue;
                // Any whole number of frames may be a take's data size.
                if (field.at == 76 && isTag(header, 0, "RIFF") &&
                    field.value % 3 == 0)
                    continue;
                bytes = header;
                put(bytes, field.at, field.value, field.size);
                const StudioCodecResult result = openResult(wav.name, bytes);
                if (result != studioCodecDamagedAudio)
                    std::cerr << "field at " << field.at << " = " << field.value
                              << ", tags " << std::string(&header[0], &header[4])
                              << " " << std::string(&header[12], &header[16])
                              << ": " << result << std::endl;
                CHECK(result == studioCodecDamagedAudio);
            }
        }
        // Half a tag: elsewhere, or not one this change goes through.
        for (const char *tag : {"RFFF", "RF6F"})
        {
            bytes = unfinished;
            memcpy(&bytes[0], tag, 4);
            writeBytes(wav.name, bytes);
            checkReader(wav, true);
            bytes.insert(bytes.begin() + 48, list.begin(), list.end());
            CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
            bytes = unfinished;
            memcpy(&bytes[0], tag, 4);
            put(bytes, 4, 100, 4);
            CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        }
        for (const char *tag : {"RI64", "RIF4", "RFF4", "FFIR"})
        {
            bytes = unfinished;
            memcpy(&bytes[0], tag, 4);
            CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        }
        for (const char *tag : {"JU64", "dU64", "LIST"})
        {
            bytes = room;
            memcpy(&bytes[12], tag, 4);
            CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        }
        // Byte-rate overflow: sampleRate * blockAlign wraps 32 bits to 0.
        bytes = room;
        put(bytes, 58, 2, 2);          // stereo
        put(bytes, 60, 0x80000000u, 4); // sampleRate
        put(bytes, 64, 0, 4);          // wrapped byteRate
        put(bytes, 68, 6, 2);          // blockAlign = 2 * 3
        CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);

        // Damaged start with odd JUNK length (27 + 1 pad = 28) and audio past 80.
        for (const uint32_t dataSize : {0u, UINT32_MAX})
        {
            bytes.assign(unfinished.begin(), unfinished.begin() + 80 + 48);
            put(bytes, 16, 27, 4);
            put(bytes, 76, dataSize, 4);
            CHECK(openResult(wav.name, bytes) == studioCodecDamagedAudio);
        }

        // Valid legacy 44-byte WAV whose finished RIFF size happens to be 72.
        {
            const Wav legacy36{wav.name, 6, 2, 24, legacyCaptureWavHeaderBytes};
            FILE *f = recordSparse(legacy36);
            std::vector<uint8_t> sz(4);
            put(sz, 0, legacy36.dataBytes(), 4);
            CHECK(pwrite(fileno(f), sz.data(), 4, 40) == 4);
            put(sz, 0, legacy36.dataBytes() + 36, 4); // 36 + 36 == 72
            CHECK(pwrite(fileno(f), sz.data(), 4, 4) == 4);
            fclose(f);
            checkReader(legacy36, true);
        }
        remove(wav.name.c_str());
    }

    // Plays from [frame] on; checks [count] frames, or up to the end.
    void checkPlays(SoLoud::AudioSourceInstance &voice, const Wav &wav,
                    uint64_t frame, uint64_t count)
    {
        constexpr unsigned int block = 512;
        std::vector<float> samples(block * 2);
        const uint64_t end = std::min(frame + count, wav.frames);
        while (frame < end)
        {
            const auto want = static_cast<unsigned int>(
                std::min<uint64_t>(block, end - frame));
            const unsigned int got =
                voice.getAudio(samples.data(), want, block);
            CHECK(got == want);
            for (unsigned int i = 0; i < got; ++i)
            {
                for (unsigned int c = 0; c < wav.channels; ++c)
                {
                    const float expected =
                        static_cast<float>(sampleAt(frame + i, c)) / 8388608.0f;
                    CHECK(std::fabs(samples[c * block + i] - expected) < 1e-6f);
                }
            }
            frame += got;
        }
    }

    double seconds(uint64_t frame)
    {
        return static_cast<double>(frame) / kRate;
    }

    void seekAndPlay(SoLoud::AudioSourceInstance &voice, const Wav &wav,
                     uint64_t place, bool readAhead)
    {
        const uint64_t first = place > kBand - 1000 ? place - (kBand - 1000) : 0;
        const uint64_t rest = place + kBand - first - 1000;
        for (int attempt = 0;; ++attempt)
        {
            CHECK(voice.seek(seconds(first), nullptr, 0) == SoLoud::SO_NO_ERROR);
            CHECK(voice.mStreamPosition == seconds(first));
            // The first read after a long seek is the voice's own. It tells
            // the reader where to go on, which has to have the rest by then.
            checkPlays(voice, wav, first, 1000);
            if (!readAhead)
            {
                checkPlays(voice, wav, first + 1000, rest);
                return;
            }
            std::this_thread::sleep_for(
                std::chrono::milliseconds(60 << std::min(attempt, 5)));
            const unsigned long long misses = SoLoud::gWavStreamReadAheadMisses;
            checkPlays(voice, wav, first + 1000, rest);
            if (SoLoud::gWavStreamReadAheadMisses == misses)
                return;
            CHECK(attempt < 8); // The reader never got there.
        }
    }

    void playLargeFile(Wav wav, bool readAhead)
    {
        std::vector<uint64_t> places;
        for (const uint64_t bytes : {2 * kGiB, 4 * kGiB})
        {
            if (wav.headerBytes + wav.dataBytes() > bytes)
                places.push_back(wav.frameAtByte(bytes));
        }
        for (const uint64_t frames : {2 * kGiB, 4 * kGiB})
        {
            if (wav.frames > frames)
                places.push_back(frames);
        }
        wav.places = places;
        writeTake(wav);

        SoLoud::gWavStreamReadAhead = readAhead;
        const unsigned long long direct = SoLoud::gWavStreamReadAheadDirectReads;
        SoLoud::WavStream stream;
        CHECK(stream.load(wav.name.c_str()) == SoLoud::SO_NO_ERROR);
        CHECK(stream.mSampleCount == wav.frames);
        CHECK(stream.mChannels == wav.channels);
        CHECK(stream.getLength() == seconds(wav.frames));
        {
            std::unique_ptr<SoLoud::AudioSourceInstance> voice(
                stream.createInstance());
            CHECK(voice != nullptr);
            voice->init(stream, 0);
            CHECK((SoLoud::gWavStreamReadAheadReaders > 0) == readAhead);
            CHECK((SoLoud::gWavStreamReadAheadRingBytes > 0) == readAhead);
            checkPlays(*voice, wav, 0, kBand);

            // Forward past every limit, to the end, and back over all of them.
            std::sort(places.begin(), places.end());
            for (const uint64_t place : places)
                seekAndPlay(*voice, wav, place, readAhead);
            seekAndPlay(*voice, wav, wav.frames, readAhead);
            float after[64];
            CHECK(voice->getAudio(after, 64, 64) == 0);
            CHECK(voice->hasEnded());
            for (size_t i = places.size(); i-- > 0;)
            {
                seekAndPlay(*voice, wav, places[i], readAhead);
                CHECK(voice->hasEnded() ==
                      (places[i] + kBand - 1000 >= wav.frames));
            }
            seekAndPlay(*voice, wav, 0, readAhead);
            // Straight from the first limit to the last and back.
            seekAndPlay(*voice, wav, places.back(), readAhead);
            seekAndPlay(*voice, wav, places.front(), readAhead);

            // Beyond the ends is the ends.
            CHECK(voice->seek(seconds(wav.frames) * 4, nullptr, 0) ==
                  SoLoud::SO_NO_ERROR);
            CHECK(voice->mStreamPosition == seconds(wav.frames));
            CHECK(voice->getAudio(after, 64, 64) == 0);
            CHECK(voice->seek(-1, nullptr, 0) == SoLoud::SO_NO_ERROR);
            checkPlays(*voice, wav, 0, 1000);
            CHECK((SoLoud::gWavStreamReadAheadDirectReads > direct) ==
                  !readAhead);
        }
        // A reader ends soon after its voice.
        for (int i = 0; SoLoud::gWavStreamReadAheadReaders > 0; ++i)
        {
            CHECK(i < 5000);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        SoLoud::gWavStreamReadAhead = true;
        remove(wav.name.c_str());
    }

    void testPlayback()
    {
        const std::string name = path("play.wav");
        for (const bool readAhead : {true, false})
        {
            // RIFF past 2 GiB, then RF64 past 4 GiB in both formats.
            playLargeFile({name, 0xFFFFFFB4 / 4, 1, 32}, readAhead);
            playLargeFile({name, 4 * kGiB / 3 + 100001, 1, 24}, readAhead);
            playLargeFile({name, 4 * kGiB / 8 + 100001, 2, 32}, readAhead);
            // Past 2^31 and 2^32 frames.
            playLargeFile({name, 4 * kGiB + 200001, 1, 24}, readAhead);
            playLargeFile({name, 4 * kGiB + 200001, 1, 32}, readAhead);
        }
    }

    // The same through the engine: a seek past 2^32 frames is heard.
    void testEngineSeek()
    {
        Wav wav{path("engine.wav"), 4 * kGiB + 200001, 1, 24};
        wav.places = {4 * kGiB};
        writeTake(wav);
        SoLoud::Soloud engine;
        CHECK(engine.init(0, SoLoud::Soloud::NULLDRIVER, kRate, 512, 2) ==
              SoLoud::SO_NO_ERROR);
        SoLoud::WavStream stream;
        CHECK(stream.load(wav.name.c_str()) == SoLoud::SO_NO_ERROR);
        const SoLoud::handle voice = engine.play(stream);
        const uint64_t from = 4 * kGiB - 1000;
        CHECK(engine.seek(voice, seconds(from)) == SoLoud::SO_NO_ERROR);
        std::vector<float> mixed(512 * 2);
        float loudest = 0;
        for (int i = 0; i < 4; ++i)
        {
            engine.mix(mixed.data(), 512);
            for (const float sample : mixed)
                loudest = std::max(loudest, std::fabs(sample));
        }
        CHECK(loudest > 0.1f);
        CHECK(std::fabs(engine.getStreamPosition(voice) -
                        seconds(from + 4 * 512)) < 0.1);
        engine.deinit();
        remove(wav.name.c_str());
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    const std::string part = argv[1];
    gDir = argv[2];
    const auto run = [](const char *name, void (*test)()) {
        test();
        std::cout << "  ok " << name << std::endl;
    };
    if (part == "playback")
    {
        run("playback from disk", testPlayback);
        run("seek through the engine", testEngineSeek);
        std::cout << "large_wav_test playback: PASS" << std::endl;
        return 0;
    }
    CHECK(part == "files");
    run("RIFF or RF64", testThreshold);
    run("headers and pad bytes", testHeaders);
    run("interrupted change to RF64", testInterruptedPromotion);
    run("change to RF64 cut inside a write", testHalfWrites);
    run("older 44-byte headers", testLegacyHeaders);
    run("RF64 variants", testRf64Variants);
    if (SANITIZED)
        std::cout << "  (sanitized: the reads of whole 4 GB files are left to "
                     "the plain run)"
                  << std::endl;
    std::cout << "large_wav_test files: PASS" << std::endl;
    return 0;
}
