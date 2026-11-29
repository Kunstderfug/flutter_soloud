// Standalone tests for the loaded-source loudness measurement
// (src/fork/loaded_source_loudness.cpp): BS.1770 K-weighted channel-summed
// power per 100 ms bin, read from the float PCM a loaded sound keeps.
//
// It links the whole plugin and drives the two exports Dart uses
// (getLoadedSourcePcmInfo, measureLoadedSourceLoudness) on a real engine on
// miniaudio's null backend. Build and run from the repository root with:
//
//   ./test/fork/run_loaded_source_loudness_test.sh [--asan|--tsan] [scenario]

#include "bindings.h"
#include "device_lifecycle_test_hooks.h"
#include "enums.h"
#include "filters/classical_k_weighting.h"
#include "fork/bindings_internal.h"
#include "fork/fork_bindings.h"
#include "fork/loaded_source_loudness.h"
#include "player.h"
#include "soloud/include/soloud_wav.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int64_t kEngineId = 4405;
constexpr unsigned int kEngineRate = 48000;
constexpr unsigned int kEngineChannels = 2;
constexpr int kPreserved = 0;
constexpr int kReleased = 1;
constexpr int kPcmF32 = 0;
constexpr int kPcmS16 = 2;
constexpr int kAuto = 4;

int gAssertions = 0;
int gFailures = 0;
#define EXPECT(cond, ...)                                                      \
  do {                                                                         \
    ++gAssertions;                                                             \
    if (!(cond)) {                                                             \
      ++gFailures;                                                             \
      std::printf("  FAIL [%s:%d]: ", __FILE__, __LINE__);                     \
      std::printf(__VA_ARGS__);                                                \
      std::printf("\n");                                                       \
    }                                                                          \
  } while (0)

void onVoiceEnded(unsigned int *h) { std::free(h); }
void onFileLoaded(enum PlayerErrors *e, char *n, unsigned int *h,
                  uint64_t *t) {
  (void)e;
  (void)n;
  (void)h;
  (void)t;
}
void onStateChanged(enum PlayerStateEvents *s) { std::free(s); }

const soloud_fork::EnginePlayer gEngine{};

// ---------------------------------------------------------------------------
// Signals and the reference measurement.

/// A tone whose level steps and ramps, with a low hum: the K-weighting's
/// shelf and high-pass both matter, and the bins differ.
std::vector<float> dynamicSignal(unsigned int rate, unsigned int channels,
                                 unsigned int frames) {
  std::vector<float> out(static_cast<size_t>(frames) * channels);
  const double pi = 3.14159265358979323846;
  for (unsigned int f = 0; f < frames; f++) {
    const double t = static_cast<double>(f) / rate;
    double amp = 0.02 + 0.5 * t / 3.0;
    if (t > 1.2 && t < 1.7) amp = 0.85;
    if (t > 2.4) amp = 0.004;
    for (unsigned int c = 0; c < channels; c++) {
      const double tone = std::sin(2.0 * pi * 997.0 * t + 0.3 * c);
      const double hum = 0.25 * std::sin(2.0 * pi * 50.0 * t);
      out[static_cast<size_t>(f) * channels + c] =
          static_cast<float>(amp * (tone + hum) * (c == 0 ? 1.0 : 0.6));
    }
  }
  return out;
}

/// The whole measurement in one pass with one filter state: what every
/// stepping of the export must reproduce.
std::vector<double> reference(const std::vector<float> &interleaved,
                              unsigned int channels, unsigned int rate) {
  const unsigned int bin = soloud_fork::loadedSourceLoudnessBinFrames(rate);
  const k_weighting::Design design = k_weighting::design(rate);
  k_weighting::ChannelState state[2] = {};
  std::vector<double> powers;
  double sum = 0.0;
  unsigned int filled = 0;
  const size_t frames = interleaved.size() / channels;
  for (size_t f = 0; f < frames; f++) {
    for (unsigned int c = 0; c < channels; c++) {
      const float s = interleaved[f * channels + c];
      const double x = std::isfinite(s) ? static_cast<double>(s) : 0.0;
      const double w = k_weighting::filter(design, state[c], x);
      sum += w * w;
    }
    if (++filled == bin) {
      powers.push_back(sum / filled);
      sum = 0.0;
      filled = 0;
    }
  }
  if (filled > 0) powers.push_back(sum / filled);
  return powers;
}

/// A 32-bit float WAV file of [interleaved].
std::vector<unsigned char> floatWav(const std::vector<float> &interleaved,
                                    unsigned int channels, unsigned int rate) {
  const uint32_t dataBytes =
      static_cast<uint32_t>(interleaved.size() * sizeof(float));
  std::vector<unsigned char> out;
  auto put32 = [&](uint32_t v) {
    for (int i = 0; i < 4; i++) out.push_back((v >> (8 * i)) & 0xff);
  };
  auto put16 = [&](uint16_t v) {
    out.push_back(v & 0xff);
    out.push_back(v >> 8);
  };
  auto tag = [&](const char *t) { out.insert(out.end(), t, t + 4); };
  tag("RIFF");
  put32(36 + dataBytes);
  tag("WAVE");
  tag("fmt ");
  put32(16);
  put16(3); // IEEE float
  put16(static_cast<uint16_t>(channels));
  put32(rate);
  put32(rate * channels * 4);
  put16(static_cast<uint16_t>(channels * 4));
  put16(32);
  tag("data");
  put32(dataBytes);
  const auto *bytes = reinterpret_cast<const unsigned char *>(interleaved.data());
  out.insert(out.end(), bytes, bytes + dataBytes);
  return out;
}

// ---------------------------------------------------------------------------
// The exports.

struct Info {
  LoadedSourceLoudnessStatus status = loadedSourceLoudnessUnsupported;
  unsigned int serialHi = 0, serialLo = 0, generationHi = 0, generationLo = 0;
  unsigned int rate = 0, channels = 0, frames = 0;
  uint64_t serial() const {
    return (static_cast<uint64_t>(serialHi) << 32) | serialLo;
  }
  uint64_t generation() const {
    return (static_cast<uint64_t>(generationHi) << 32) | generationLo;
  }
};

Info info(unsigned int hash) {
  Info i;
  i.status = getLoadedSourcePcmInfo(hash, &i.serialHi, &i.serialLo,
                                    &i.generationHi, &i.generationLo, &i.rate,
                                    &i.channels, &i.frames);
  return i;
}

struct Step {
  LoadedSourceLoudnessStatus status;
  unsigned int written;
};

Step measureStep(unsigned int hash, const Info &i, unsigned int start,
                 unsigned int frames, double *state, double *powers,
                 unsigned int maxPowers = soloud_fork::kLoadedSourceLoudnessMaxPowers,
                 int binOverride = -1) {
  unsigned int written = 12345;
  const unsigned int bin =
      binOverride >= 0 ? static_cast<unsigned int>(binOverride)
                       : soloud_fork::loadedSourceLoudnessBinFrames(i.rate);
  const LoadedSourceLoudnessStatus status = measureLoadedSourceLoudness(
      hash, i.serialHi, i.serialLo, i.generationHi, i.generationLo, start,
      frames, bin, state, powers, maxPowers, &written);
  return {status, written};
}

/// Measures the whole sound in steps of [stepBins] bins.
LoadedSourceLoudnessStatus measureAll(unsigned int hash, const Info &i,
                                      unsigned int stepBins,
                                      std::vector<double> &out) {
  out.clear();
  const unsigned int bin = soloud_fork::loadedSourceLoudnessBinFrames(i.rate);
  double state[soloud_fork::kLoadedSourceLoudnessStateSize] = {};
  double powers[soloud_fork::kLoadedSourceLoudnessMaxPowers];
  for (unsigned int start = 0; start < i.frames;) {
    const unsigned int frames = std::min(stepBins * bin, i.frames - start);
    const Step s = measureStep(hash, i, start, frames, state, powers);
    if (s.status != loadedSourceLoudnessOk) return s.status;
    out.insert(out.end(), powers, powers + s.written);
    start += frames;
  }
  return loadedSourceLoudnessOk;
}

double maxRelativeDiff(const std::vector<double> &a,
                       const std::vector<double> &b) {
  if (a.size() != b.size()) return std::numeric_limits<double>::infinity();
  double worst = 0.0;
  for (size_t k = 0; k < a.size(); k++) {
    const double scale = std::max(std::fabs(b[k]), 1e-30);
    worst = std::max(worst, std::fabs(a[k] - b[k]) / scale);
  }
  return worst;
}

unsigned int loadBytes(const std::string &name,
                       std::vector<unsigned char> bytes) {
  unsigned int hash = 0;
  const PlayerErrors err =
      loadMem(const_cast<char *>(name.c_str()), bytes.data(),
              static_cast<int>(bytes.size()), 1, &hash);
  EXPECT(err == noError || err == fileAlreadyLoaded, "loadMem %s: %d",
         name.c_str(), static_cast<int>(err));
  return hash;
}

unsigned int floatStream(int bufferingType, int format, unsigned int rate,
                         unsigned int channels) {
  unsigned int hash = 0;
  const PlayerErrors err =
      setBufferStream(&hash, 64u << 20, bufferingType, 0.0, rate, channels,
                      format, nullptr, nullptr);
  EXPECT(err == noError, "setBufferStream: %d", static_cast<int>(err));
  return hash;
}

void addFloats(unsigned int hash, const std::vector<float> &data) {
  const auto *bytes = reinterpret_cast<const unsigned char *>(data.data());
  const size_t total = data.size() * sizeof(float);
  for (size_t off = 0; off < total; off += 64 * 1024) {
    const unsigned int len =
        static_cast<unsigned int>(std::min<size_t>(64 * 1024, total - off));
    const PlayerErrors err = addAudioDataStream(hash, bytes + off, len);
    EXPECT(err == noError, "addAudioDataStream: %d", static_cast<int>(err));
  }
}

std::vector<unsigned char> readFile(const char *path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------------------
// Scenarios.

void binFrames() {
  std::printf("bin-frames: 100 ms rounded half away from zero\n");
  using soloud_fork::loadedSourceLoudnessBinFrames;
  EXPECT(loadedSourceLoudnessBinFrames(48000) == 4800, "48000");
  EXPECT(loadedSourceLoudnessBinFrames(44100) == 4410, "44100");
  EXPECT(loadedSourceLoudnessBinFrames(22050) == 2205, "22050");
  EXPECT(loadedSourceLoudnessBinFrames(11025) == 1103, "11025 -> %u",
         loadedSourceLoudnessBinFrames(11025));
  EXPECT(loadedSourceLoudnessBinFrames(8000) == 800, "8000");
  EXPECT(loadedSourceLoudnessBinFrames(384000) == 38400, "384000");
  EXPECT(loadedSourceLoudnessBinFrames(4) == 1, "at least one frame");
  EXPECT(soloud_fork::kLoadedSourceLoudnessMaxPowers ==
             (soloud_fork::kLoadedSourceLoudnessMaxStepFrames + 799) / 800,
         "max powers covers the largest step at the lowest rate");
}

void wavParity(unsigned int channels, unsigned int rate, bool printGolden) {
  std::printf("wav-parity: %u ch, %u Hz Wav matches the one-pass reference\n",
              channels, rate);
  // 3.37 s: the last bin is partial.
  const unsigned int frames = rate * 337 / 100;
  const std::vector<float> pcm = dynamicSignal(rate, channels, frames);
  const unsigned int hash =
      loadBytes("lsl-wav-" + std::to_string(channels) + "-" +
                    std::to_string(rate),
                floatWav(pcm, channels, rate));
  const Info i = info(hash);
  EXPECT(i.status == loadedSourceLoudnessOk, "info: %d", i.status);
  EXPECT(i.rate == rate && i.channels == channels && i.frames == frames,
         "info shape %u/%u/%u", i.rate, i.channels, i.frames);
  EXPECT(i.serial() != 0 && i.generation() == 0, "serial %llu generation %llu",
         static_cast<unsigned long long>(i.serial()),
         static_cast<unsigned long long>(i.generation()));

  const std::vector<double> expected = reference(pcm, channels, rate);
  const unsigned int bin = soloud_fork::loadedSourceLoudnessBinFrames(rate);
  EXPECT(expected.size() == (frames + bin - 1) / bin, "reference bins");
  const unsigned int largest = soloud_fork::kLoadedSourceLoudnessMaxStepFrames / bin;
  for (unsigned int stepBins : {largest, 1u, 3u, 7u}) {
    std::vector<double> got;
    const LoadedSourceLoudnessStatus status = measureAll(hash, i, stepBins, got);
    EXPECT(status == loadedSourceLoudnessOk, "steps of %u bins: %d", stepBins,
           status);
    const double diff = maxRelativeDiff(got, expected);
    EXPECT(diff <= 1e-12, "steps of %u bins: %zu bins, max rel diff %.3g",
           stepBins, got.size(), diff);
  }
  if (printGolden) {
    std::printf("  golden (%u ch %u Hz, %zu bins):", channels, rate,
                expected.size());
    for (size_t k : {size_t(0), size_t(5), size_t(13), size_t(20), size_t(30),
                     expected.size() - 1})
      std::printf(" [%zu]=%.17g", k, expected[k]);
    std::printf("\n");
  }
  disposeSound(hash);
}

/// The interleaved PCM a loaded Wav keeps, read under the sounds lock: the
/// reference for a compressed file, whose decode the test does not repeat.
std::vector<float> wavPcm(unsigned int hash, unsigned int &rate,
                          unsigned int &channels) {
  auto lock = gEngine->lockSounds();
  ActiveSound *sound = gEngine->findByHashUnlocked(hash);
  std::vector<float> out;
  if (sound == nullptr || sound->soundType != TYPE_WAV) return out;
  auto *wav = static_cast<SoLoud::Wav *>(sound->sound.get());
  rate = static_cast<unsigned int>(wav->mBaseSamplerate);
  channels = wav->mChannels;
  const unsigned int frames = wav->mActualSampleCount;
  out.resize(static_cast<size_t>(frames) * channels);
  for (unsigned int f = 0; f < frames; f++)
    for (unsigned int c = 0; c < channels; c++)
      out[static_cast<size_t>(f) * channels + c] =
          wav->mData[static_cast<size_t>(c) * wav->mSampleCount + f];
  return out;
}

/// Natively, Opus, Vorbis and FLAC files loaded into memory become a Wav
/// (Player::decodeMem tries Wav first): the measurement reads its float
/// memory. The web never takes this path: its loadMem feeds the bytes to a
/// decoded stream instead (see decodedStreams).
void compressedFiles() {
  std::printf("compressed: Opus, Vorbis and FLAC load into measurable memory\n");
  for (const char *path : {"example/assets/audio/sample-OPUS.opus",
                           "example/assets/audio/sample-vorbis.ogg",
                           "example/assets/audio/sample-FLAC.flac"}) {
    const std::vector<unsigned char> bytes = readFile(path);
    EXPECT(!bytes.empty(), "%s missing", path);
    if (bytes.empty()) continue;
    const unsigned int hash = loadBytes(std::string("lsl-") + path, bytes);
    unsigned int rate = 0, channels = 0;
    const std::vector<float> pcm = wavPcm(hash, rate, channels);
    EXPECT(!pcm.empty(), "%s should load as a Wav", path);
    const Info i = info(hash);
    EXPECT(i.status == loadedSourceLoudnessOk && i.rate == rate &&
               i.channels == channels &&
               static_cast<size_t>(i.frames) * channels == pcm.size(),
           "%s info: %d %u/%u/%u", path, i.status, i.rate, i.channels,
           i.frames);
    std::printf("  %s: Wav, %u Hz, %u ch, %u frames\n", path, i.rate,
                i.channels, i.frames);
    if (pcm.empty()) {
      disposeSound(hash);
      continue;
    }
    const std::vector<double> expected = reference(pcm, channels, rate);
    for (unsigned int stepBins : {13u, 2u}) {
      std::vector<double> got;
      EXPECT(measureAll(hash, i, stepBins, got) == loadedSourceLoudnessOk,
             "%s measure", path);
      const double diff = maxRelativeDiff(got, expected);
      EXPECT(diff <= 1e-12, "%s steps of %u bins: max rel diff %.3g", path,
             stepBins, diff);
    }
    disposeSound(hash);
  }
}

void streams() {
  std::printf("streams: only complete PRESERVED float streams; a reset is a "
              "new generation\n");
  const unsigned int rate = 44100;
  const std::vector<float> pcm = dynamicSignal(rate, 2, rate * 2 + 1234);

  const unsigned int hash = floatStream(kPreserved, kPcmF32, rate, 2);
  addFloats(hash, pcm);
  EXPECT(info(hash).status == loadedSourceLoudnessUnsupported,
         "a stream still receiving data is unsupported");
  setDataIsEnded(hash);
  const Info first = info(hash);
  EXPECT(first.status == loadedSourceLoudnessOk, "ended stream: %d",
         first.status);
  EXPECT(first.generation() == 0 && first.frames == pcm.size() / 2,
         "generation %llu, frames %u",
         static_cast<unsigned long long>(first.generation()), first.frames);
  std::vector<double> got;
  EXPECT(measureAll(hash, first, 14, got) == loadedSourceLoudnessOk,
         "stream measure");
  EXPECT(maxRelativeDiff(got, reference(pcm, 2, rate)) <= 1e-12,
         "stream parity");

  resetBufferStream(hash);
  EXPECT(info(hash).status == loadedSourceLoudnessUnsupported,
         "a reset stream is empty and unended");
  double state[8] = {};
  double powers[82];
  EXPECT(measureStep(hash, first, 0, 4410, state, powers).status ==
             loadedSourceLoudnessSourceChanged,
         "measuring the old generation after a reset");
  addFloats(hash, pcm);
  setDataIsEnded(hash);
  const Info second = info(hash);
  EXPECT(second.status == loadedSourceLoudnessOk &&
             second.generation() == first.generation() + 1 &&
             second.serial() == first.serial(),
         "refilled: status %d generation %llu", second.status,
         static_cast<unsigned long long>(second.generation()));
  EXPECT(measureStep(hash, first, 0, 4410, state, powers).status ==
             loadedSourceLoudnessSourceChanged,
         "the old generation stays rejected after a refill");
  EXPECT(measureStep(hash, second, 0, 4410, state, powers).status ==
             loadedSourceLoudnessOk,
         "the new generation measures");
  disposeSound(hash);

  // Non-finite samples count as silence.
  std::vector<float> holes = dynamicSignal(rate, 1, rate);
  holes[100] = std::numeric_limits<float>::quiet_NaN();
  holes[5000] = std::numeric_limits<float>::infinity();
  holes[9000] = -std::numeric_limits<float>::infinity();
  const unsigned int nanHash = floatStream(kPreserved, kPcmF32, rate, 1);
  addFloats(nanHash, holes);
  setDataIsEnded(nanHash);
  const Info nanInfo = info(nanHash);
  EXPECT(measureAll(nanHash, nanInfo, 5, got) == loadedSourceLoudnessOk,
         "non-finite measure");
  bool allFinite = true;
  for (double p : got) allFinite = allFinite && std::isfinite(p);
  EXPECT(allFinite && maxRelativeDiff(got, reference(holes, 1, rate)) <= 1e-12,
         "non-finite samples count as zero");
  disposeSound(nanHash);

  struct Rejected {
    const char *what;
    int buffering;
    int format;
    unsigned int rate;
    unsigned int channels;
  };
  for (const Rejected &r :
       {Rejected{"RELEASED", kReleased, kPcmF32, 44100, 2},
        Rejected{"s16", kPreserved, kPcmS16, 44100, 2},
        Rejected{"3 channels", kPreserved, kPcmF32, 44100, 3},
        Rejected{"7999 Hz", kPreserved, kPcmF32, 7999, 1},
        Rejected{"384001 Hz", kPreserved, kPcmF32, 384001, 1}}) {
    const unsigned int h = floatStream(r.buffering, r.format, r.rate, r.channels);
    std::vector<float> data(static_cast<size_t>(r.channels) * 8000, 0.1f);
    if (r.format == kPcmS16) data.resize(data.size() / 2);
    addFloats(h, data);
    setDataIsEnded(h);
    const Info ri = info(h);
    EXPECT(ri.status == loadedSourceLoudnessUnsupported && ri.serialLo == 0 &&
               ri.frames == 0,
           "%s stream: %d", r.what, ri.status);
    disposeSound(h);
  }
}

/// Encoded bytes fed to a PRESERVED BufferType::AUTO stream, the way the web
/// loads MP3, FLAC, Ogg, Opus and WAV (lib/src/soloud.dart _loadMemWeb).
unsigned int autoStream(const std::vector<unsigned char> &bytes,
                        size_t chunk) {
  const unsigned int hash = floatStream(kPreserved, kAuto, 44100, 2);
  for (size_t off = 0; off < bytes.size(); off += chunk) {
    const unsigned int len =
        static_cast<unsigned int>(std::min(chunk, bytes.size() - off));
    const PlayerErrors err = addAudioDataStream(hash, bytes.data() + off, len);
    EXPECT(err == noError, "addAudioDataStream: %d", static_cast<int>(err));
  }
  return hash;
}

bool barrierReached(soloud_test::DeviceBarrier barrier, int ms) {
  auto done = std::make_shared<std::atomic<bool>>(false);
  std::thread([barrier, done] {
    soloud_test::waitBarrierReached(barrier);
    done->store(true);
  }).detach();
  for (int i = 0; i < ms / 5 && !done->load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return done->load();
}

/// Decoded streams: measured once their decoder has finished on the caller's
/// thread; rejected while bytes wait, and whenever setDataIsEnded() handed
/// leftovers to the native background decode thread (its decoder is not
/// synchronised with the measurement).
void decodedStreams() {
  std::printf("decoded: AUTO streams measure once fully decoded, never with "
              "a decode thread\n");
  const unsigned int rate = 44100;

  // A float WAV decodes exactly: the measurement matches the one-pass
  // reference of the PCM it was made from.
  const std::vector<float> pcm = dynamicSignal(rate, 2, rate * 3 + 777);
  const unsigned int wavHash = autoStream(floatWav(pcm, 2, rate), 64 * 1024);
  EXPECT(info(wavHash).status == loadedSourceLoudnessUnsupported,
         "an AUTO stream still receiving bytes is unsupported");
  setDataIsEnded(wavHash);
  const Info wav = info(wavHash);
  EXPECT(wav.status == loadedSourceLoudnessOk && wav.rate == rate &&
             wav.channels == 2 && wav.frames == pcm.size() / 2,
         "decoded WAV info: %d %u/%u/%u", wav.status, wav.rate, wav.channels,
         wav.frames);
  std::vector<double> got;
  EXPECT(measureAll(wavHash, wav, 9, got) == loadedSourceLoudnessOk,
         "decoded WAV measure");
  EXPECT(maxRelativeDiff(got, reference(pcm, 2, rate)) <= 1e-12,
         "decoded WAV parity: %zu bins", got.size());

  // A reset is a new generation; the old one stays rejected.
  resetBufferStream(wavHash);
  EXPECT(info(wavHash).status == loadedSourceLoudnessUnsupported,
         "a reset AUTO stream is empty and unended");
  double state[soloud_fork::kLoadedSourceLoudnessStateSize] = {};
  double powers[soloud_fork::kLoadedSourceLoudnessMaxPowers];
  EXPECT(measureStep(wavHash, wav, 0, 4410, state, powers).status ==
             loadedSourceLoudnessSourceChanged,
         "the decoded WAV's old generation after a reset");
  disposeSound(wavHash);

  // Real files, against the same file loaded into a Wav. Decoders differ in
  // priming and integer scaling, so the check is loose: the same length and
  // powers within 1%.
  for (const char *path : {"example/assets/audio/sample-FLAC.flac",
                           "example/assets/audio/sample-MP3.mp3"}) {
    const std::vector<unsigned char> bytes = readFile(path);
    EXPECT(!bytes.empty(), "%s missing", path);
    if (bytes.empty()) continue;
    const unsigned int hash = autoStream(bytes, 128 * 1024);
    setDataIsEnded(hash);
    const Info i = info(hash);
    EXPECT(i.status == loadedSourceLoudnessOk && i.frames > 0,
           "%s decoded info: %d %u/%u/%u", path, i.status, i.rate, i.channels,
           i.frames);
    std::printf("  %s: AUTO stream, %u Hz, %u ch, %u frames\n", path, i.rate,
                i.channels, i.frames);
    if (i.status != loadedSourceLoudnessOk) {
      disposeSound(hash);
      continue;
    }
    EXPECT(measureAll(hash, i, 13, got) == loadedSourceLoudnessOk,
           "%s measure", path);
    const unsigned int bin = soloud_fork::loadedSourceLoudnessBinFrames(i.rate);
    EXPECT(got.size() == (i.frames + bin - 1) / bin, "%s: %zu bins", path,
           got.size());

    const unsigned int wavFileHash =
        loadBytes(std::string("lsl-wav-") + path, bytes);
    unsigned int wavRate = 0, wavChannels = 0;
    const std::vector<float> wavFile = wavPcm(wavFileHash, wavRate, wavChannels);
    disposeSound(wavFileHash);
    EXPECT(wavRate == i.rate && wavChannels == i.channels,
           "%s: Wav %u Hz %u ch", path, wavRate, wavChannels);
    const std::vector<double> expected = reference(wavFile, wavChannels, wavRate);
    // Bins with real signal; near-silent bins amplify any decoder difference.
    double peak = 0.0;
    for (double p : expected) peak = std::max(peak, p);
    double worst = 0.0;
    const size_t n = std::min(got.size(), expected.size());
    for (size_t k = 0; k < n; k++) {
      if (expected[k] < peak * 1e-4) continue;
      worst = std::max(worst, std::fabs(got[k] - expected[k]) / expected[k]);
    }
    std::printf("    %zu bins (Wav %zu), worst audible-bin rel diff %.3g\n",
                got.size(), expected.size(), worst);
    // The browser test (test/common/loaded_source_loudness_web_test.dart)
    // checks its decoded streams against these.
    std::printf("    golden:");
    for (size_t k : {size_t(5), size_t(40), size_t(75), size_t(110),
                     got.size() - 2})
      std::printf(" [%zu]=%.10g", k, got[k]);
    std::printf("\n");
    EXPECT(peak > 0.0 && worst <= 0.01, "%s: worst rel diff %.3g", path, worst);
    const size_t lengthDiff =
        got.size() > expected.size() ? got.size() - expected.size()
                                     : expected.size() - got.size();
    EXPECT(lengthDiff <= 1, "%s: %zu bins vs Wav %zu", path, got.size(),
           expected.size());
    disposeSound(hash);
  }

  // setDataIsEnded() decodes 16384 samples itself and gives the rest to the
  // background decode thread. Its first 4 KiB of explosion.mp3 decode to
  // 25438 samples, so the thread runs; it parks at the barrier with the
  // stream ended and decoded data in the buffer.
  std::vector<unsigned char> mp3 = readFile("example/assets/audio/explosion.mp3");
  EXPECT(mp3.size() > 4096, "explosion.mp3 missing");
  if (mp3.size() <= 4096) return;
  mp3.resize(4096);
  const unsigned int pendingHash = autoStream(mp3, mp3.size());
  soloud_test::armBarrier(soloud_test::DeviceBarrier::bufferStreamBackgroundDecoded);
  setDataIsEnded(pendingHash);
  const bool parked = barrierReached(
      soloud_test::DeviceBarrier::bufferStreamBackgroundDecoded, 3000);
  EXPECT(parked, "the decode thread should run for the rest of the MP3");
  EXPECT(info(pendingHash).status == loadedSourceLoudnessUnsupported,
         "unsupported while the decode thread decodes");
  soloud_test::releaseBarrier(soloud_test::DeviceBarrier::bufferStreamBackgroundDecoded);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT(info(pendingHash).status == loadedSourceLoudnessUnsupported,
         "still unsupported after the thread finished: it is not joined "
         "until a reset or dispose");
  resetBufferStream(pendingHash);
  EXPECT(info(pendingHash).status == loadedSourceLoudnessUnsupported,
         "a reset stream is empty and unended");
  disposeSound(pendingHash);
}

void reload() {
  std::printf("reload: a disposed hash reused by a new load has a new serial\n");
  const std::vector<float> pcm = dynamicSignal(44100, 2, 44100);
  const std::vector<unsigned char> wav = floatWav(pcm, 2, 44100);
  const unsigned int hash = loadBytes("lsl-reload", wav);
  const Info old = info(hash);
  disposeSound(hash);
  double state[8] = {};
  double powers[82];
  EXPECT(info(hash).status == loadedSourceLoudnessInvalidArgument,
         "an unknown hash is an invalid argument");
  EXPECT(measureStep(hash, old, 0, 4410, state, powers).status ==
             loadedSourceLoudnessSourceChanged,
         "a disposed sound is a changed source");
  const unsigned int again = loadBytes("lsl-reload", wav);
  EXPECT(again == hash, "the name hashes the same (%u vs %u)", again, hash);
  const Info fresh = info(again);
  EXPECT(fresh.status == loadedSourceLoudnessOk &&
             fresh.serial() > old.serial(),
         "new serial %llu after %llu",
         static_cast<unsigned long long>(fresh.serial()),
         static_cast<unsigned long long>(old.serial()));
  EXPECT(measureStep(again, old, 0, 4410, state, powers).status ==
             loadedSourceLoudnessSourceChanged,
         "the old serial does not measure the new load");
  EXPECT(measureStep(again, fresh, 0, 4410, state, powers).status ==
             loadedSourceLoudnessOk,
         "the new serial measures");
  disposeSound(again);
}

void invalidArguments() {
  std::printf("invalid-arguments: the step rules\n");
  const unsigned int rate = 44100;
  const unsigned int frames = 4410 * 20 + 77;
  const unsigned int hash =
      loadBytes("lsl-args", floatWav(dynamicSignal(rate, 2, frames), 2, rate));
  const Info i = info(hash);
  double powers[82];
  auto expectInvalid = [&](const char *what, Step s) {
    EXPECT(s.status == loadedSourceLoudnessInvalidArgument && s.written == 0,
           "%s: status %d written %u", what, s.status, s.written);
  };
  double state[8] = {};
  expectInvalid("zero frames", measureStep(hash, i, 0, 0, state, powers));
  expectInvalid("too many frames",
                measureStep(hash, i, 0, 65537, state, powers));
  expectInvalid("wrong bin",
                measureStep(hash, i, 0, 4400, state, powers, 82, 4400));
  expectInvalid("zero bin", measureStep(hash, i, 0, 4410, state, powers, 82, 0));
  expectInvalid("misaligned start",
                measureStep(hash, i, 10, 4410, state, powers));
  expectInvalid("partial bins before the end",
                measureStep(hash, i, 0, 4411, state, powers));
  expectInvalid("past the end",
                measureStep(hash, i, 4410 * 20, 4410, state, powers));
  expectInvalid("too few powers",
                measureStep(hash, i, 0, 4410 * 3, state, powers, 2));
  expectInvalid("null state", measureStep(hash, i, 0, 4410, nullptr, powers));
  expectInvalid("null powers", measureStep(hash, i, 0, 4410, state, nullptr));
  double nanState[8] = {0, 0, std::nan(""), 0, 0, 0, 0, 0};
  expectInvalid("non-finite state",
                measureStep(hash, i, 0, 4410, nanState, powers));
  Info zero = i;
  zero.serialHi = zero.serialLo = 0;
  expectInvalid("serial 0", measureStep(hash, zero, 0, 4410, state, powers));
  const Step last = measureStep(hash, i, 4410 * 20, 77, state, powers);
  EXPECT(last.status == loadedSourceLoudnessOk && last.written == 1,
         "a partial final step: %d, %u", last.status, last.written);
  unsigned int out = 99;
  EXPECT(measureLoadedSourceLoudness(hash, 0, 1, 0, 0, 0, 4410, 4410, state,
                                     powers, 82, nullptr) ==
             loadedSourceLoudnessInvalidArgument,
         "null powersWritten");
  EXPECT(getLoadedSourcePcmInfo(hash, nullptr, &out, &out, &out, &out, &out,
                                &out) == loadedSourceLoudnessInvalidArgument,
         "null info output");
  disposeSound(hash);
}

// The copy hook's scenarios.
std::atomic<int> gHookMode{0};
std::atomic<unsigned int> gHookChunk{1};
std::atomic<unsigned int> gHookHash{0};
std::atomic<bool> gHolderLocked{false};
std::atomic<bool> gReleaseHolder{false};
std::thread gHolder;

void copyHook(unsigned int chunk) {
  if (chunk != gHookChunk.load()) return;
  switch (gHookMode.load()) {
  case 1: // Another thread takes sounds_mutex before the next copy.
    gHolder = std::thread([] {
      auto lock = gEngine->lockSounds();
      gHolderLocked.store(true);
      while (!gReleaseHolder.load()) std::this_thread::yield();
    });
    while (!gHolderLocked.load()) std::this_thread::yield();
    break;
  case 2: // The sound goes away mid-step.
    gEngine->disposeSound(gHookHash.load());
    break;
  case 3: // The stream is reset mid-step.
    resetBufferStream(gHookHash.load());
    break;
  default:
    break;
  }
}

void contention() {
  std::printf("contention: busy and changed sources write nothing\n");
  const unsigned int rate = 48000;
  const std::vector<float> pcm = dynamicSignal(rate, 2, rate * 2);
  const unsigned int hash = loadBytes("lsl-busy", floatWav(pcm, 2, rate));
  const Info i = info(hash);
  const std::vector<double> expected = reference(pcm, 2, rate);
  soloud_fork::setLoadedSourceLoudnessCopyHookForTest(copyHook);

  auto sentinelState = [](double *s) {
    for (int k = 0; k < 8; k++) s[k] = 0.0;
  };
  double state[8];
  double powers[82];
  sentinelState(state);
  for (double &p : powers) p = -7.0;

  gHookMode.store(1);
  const Step busy = measureStep(hash, i, 0, 4800 * 13, state, powers);
  gReleaseHolder.store(true);
  gHolder.join();
  gHookMode.store(0);
  bool untouched = true;
  for (double p : powers) untouched = untouched && p == -7.0;
  for (double s : state) untouched = untouched && s == 0.0;
  EXPECT(busy.status == loadedSourceLoudnessBusy && busy.written == 0 &&
             untouched,
         "a held sounds_mutex is busy and writes nothing: %d, %u, %d",
         busy.status, busy.written, untouched);
  // The retry of the very same step gives the uncontended result.
  std::vector<double> got;
  EXPECT(measureAll(hash, i, 13, got) == loadedSourceLoudnessOk, "retry");
  EXPECT(maxRelativeDiff(got, expected) <= 1e-12, "retry parity");

  // An admission held elsewhere (an init or dispose in progress) is busy.
  {
    std::atomic<bool> held{false}, release{false};
    std::thread t([&] {
      soloud_fork::InitDeinitTryLock admission;
      held.store(admission.ownsLock());
      while (!release.load()) std::this_thread::yield();
    });
    while (!held.load()) std::this_thread::yield();
    unsigned int written = 5;
    EXPECT(info(hash).status == loadedSourceLoudnessBusy,
           "info is busy while init_deinit_mutex is held");
    EXPECT(measureLoadedSourceLoudness(hash, i.serialHi, i.serialLo, 0, 0, 0,
                                       4800, 4800, state, powers, 82,
                                       &written) == loadedSourceLoudnessBusy &&
               written == 0,
           "measure is busy while init_deinit_mutex is held");
    release.store(true);
    t.join();
  }

  // Disposal between two copies of one step.
  gHookHash.store(hash);
  gHookMode.store(2);
  for (double &p : powers) p = -7.0;
  const Step gone = measureStep(hash, i, 0, 4800 * 13, state, powers);
  gHookMode.store(0);
  untouched = true;
  for (double p : powers) untouched = untouched && p == -7.0;
  EXPECT(gone.status == loadedSourceLoudnessSourceChanged && gone.written == 0 &&
             untouched,
         "disposal mid-step: %d, %u, %d", gone.status, gone.written, untouched);

  // A reset between two copies of one step.
  const unsigned int stream = floatStream(kPreserved, kPcmF32, rate, 2);
  addFloats(stream, pcm);
  setDataIsEnded(stream);
  const Info si = info(stream);
  gHookHash.store(stream);
  gHookMode.store(3);
  const Step reset = measureStep(stream, si, 0, 4800 * 13, state, powers);
  gHookMode.store(0);
  EXPECT(reset.status == loadedSourceLoudnessSourceChanged && reset.written == 0,
         "reset mid-step: %d, %u", reset.status, reset.written);
  disposeSound(stream);

  // After the last copy of a step, only the final revalidation stands between
  // a changed source and a committed result. A 62400-frame step copies 16
  // sub-chunks of at most 4096 frames: the last is chunk 15.
  const unsigned int step = 4800 * 13;
  const unsigned int lastChunk =
      (step + soloud_fork::kLoadedSourceLoudnessCopyFrames - 1) /
          soloud_fork::kLoadedSourceLoudnessCopyFrames -
      1;
  gHookChunk.store(lastChunk);
  auto expectNothingWritten = [&](const char *what, Step s,
                                  LoadedSourceLoudnessStatus want) {
    bool same = true;
    for (double p : powers) same = same && p == -7.0;
    for (double v : state) same = same && v == 0.0;
    EXPECT(s.status == want && s.written == 0 && same,
           "%s after the last copy: %d, %u, untouched %d", what, s.status,
           s.written, same);
  };
  for (int mode : {2, 3, 1}) {
    const unsigned int h = floatStream(kPreserved, kPcmF32, rate, 2);
    addFloats(h, pcm);
    setDataIsEnded(h);
    const Info hi = info(h);
    sentinelState(state);
    for (double &p : powers) p = -7.0;
    gHookHash.store(h);
    gHolderLocked.store(false);
    gReleaseHolder.store(false);
    gHookMode.store(mode);
    const Step s = measureStep(h, hi, 0, step, state, powers);
    gHookMode.store(0);
    if (mode == 1) {
      gReleaseHolder.store(true);
      gHolder.join();
    }
    expectNothingWritten(mode == 2   ? "disposal"
                         : mode == 3 ? "reset"
                                     : "a held sounds_mutex",
                         s,
                         mode == 1 ? loadedSourceLoudnessBusy
                                   : loadedSourceLoudnessSourceChanged);
    if (mode != 2) disposeSound(h);
  }
  gHookChunk.store(1);
  soloud_fork::setLoadedSourceLoudnessCopyHookForTest(nullptr);
}

void voicesUntouched() {
  std::printf("voices: measuring leaves a playing sound's voice alone\n");
  const unsigned int rate = 48000;
  const unsigned int hash = loadBytes(
      "lsl-voice", floatWav(dynamicSignal(rate, 2, rate * 2), 2, rate));
  unsigned int handle = 0;
  const PlayerErrors err =
      play(hash, 0, 1.0f, 0.0f, true, false, 0.0, 0.0, -1, -1, 1.0f, &handle);
  EXPECT(err == noError && handle != 0, "play: %d", static_cast<int>(err));
  seek(handle, 0.5f);
  const double before = getPosition(handle);
  std::vector<double> got;
  EXPECT(measureAll(hash, info(hash), 13, got) == loadedSourceLoudnessOk,
         "measure with a voice");
  EXPECT(getPosition(handle) == before && getPause(handle) == 1,
         "the paused voice did not move (%f -> %f)", before,
         getPosition(handle));
  disposeSound(hash);
}

void serialExhaustion() {
  std::printf("serials: saturate at UINT64_MAX instead of wrapping\n");
  const std::vector<unsigned char> wav =
      floatWav(dynamicSignal(8000, 1, 8000), 1, 8000);
  soloud_fork::setNextLoadedSourceSerialForTest(
      std::numeric_limits<uint64_t>::max() - 1);
  const unsigned int last = loadBytes("lsl-serial-last", wav);
  const Info li = info(last);
  EXPECT(li.status == loadedSourceLoudnessOk &&
             li.serial() == std::numeric_limits<uint64_t>::max() - 1,
         "the last serial: %d %llu", li.status,
         static_cast<unsigned long long>(li.serial()));
  const unsigned int none = loadBytes("lsl-serial-none", wav);
  EXPECT(info(none).status == loadedSourceLoudnessUnsupported,
         "a load after the last serial is unsupported");
  EXPECT(Player::nextLoadedSourceSerial() == 0, "stays saturated");
  disposeSound(last);
  disposeSound(none);
  soloud_fork::setNextLoadedSourceSerialForTest(1u << 20);
}

void stress() {
  std::printf("stress: measuring while sounds load, play and go away\n");
  const unsigned int rate = 44100;
  const std::vector<float> pcm = dynamicSignal(rate, 2, rate * 3);
  const std::vector<unsigned char> wav = floatWav(pcm, 2, rate);
  const std::vector<double> expected = reference(pcm, 2, rate);
  std::atomic<unsigned int> current{loadBytes("lsl-stress", wav)};
  std::atomic<bool> stop{false};
  std::atomic<int> ok{0}, busy{0}, changed{0}, mismatched{0}, unexpected{0};

  std::thread measurer([&] {
    while (!stop.load()) {
      const unsigned int hash = current.load();
      const Info i = info(hash);
      if (i.status != loadedSourceLoudnessOk) {
        if (i.status == loadedSourceLoudnessBusy) busy++;
        else if (i.status == loadedSourceLoudnessInvalidArgument) changed++;
        else unexpected++;
        continue;
      }
      std::vector<double> got;
      const LoadedSourceLoudnessStatus s = measureAll(hash, i, 13, got);
      if (s == loadedSourceLoudnessOk) {
        ok++;
        if (maxRelativeDiff(got, expected) > 1e-12) mismatched++;
      } else if (s == loadedSourceLoudnessBusy) {
        busy++;
      } else if (s == loadedSourceLoudnessSourceChanged) {
        changed++;
      } else {
        unexpected++;
      }
    }
  });
  std::thread churn([&] {
    for (int round = 0; round < 40 && !stop.load(); round++) {
      const unsigned int hash = current.load();
      unsigned int handle = 0;
      play(hash, 0, 0.2f, 0.0f, false, false, 0.0, 0.0, -1, -1, 1.0f, &handle);
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
      disposeSound(hash);
      current.store(loadBytes("lsl-stress", wav));
    }
    stop.store(true);
  });
  churn.join();
  measurer.join();
  std::printf("  ok %d, busy %d, changed %d\n", ok.load(), busy.load(),
              changed.load());
  EXPECT(ok.load() > 0, "some measurements completed");
  EXPECT(mismatched.load() == 0, "%d completed measurements differ",
         mismatched.load());
  EXPECT(unexpected.load() == 0, "%d unexpected statuses", unexpected.load());
  disposeSound(current.load());
}

} // namespace

int main(int argc, char **argv) {
  const std::string only = argc > 1 ? argv[1] : "";
  const auto want = [&](const char *name) {
    return only.empty() || only == name;
  };

  setAudioDeviceIdleTimeout(600000);
  prepareEngineInit(kEngineId);
  if (initEngine(-1, kEngineRate, 2048, kEngineChannels, 1, 0, 0) != noError) {
    std::printf("engine did not start\n");
    return 2;
  }
  setDartEventCallback(onVoiceEnded, onFileLoaded, onStateChanged, kEngineId);

  if (want("bin-frames")) binFrames();
  if (want("wav-parity")) {
    wavParity(1, 44100, false);
    wavParity(2, 48000, true);
    wavParity(2, 11025, false);
  }
  if (want("compressed")) compressedFiles();
  if (want("streams")) streams();
  if (want("decoded")) decodedStreams();
  if (want("reload")) reload();
  if (want("invalid-arguments")) invalidArguments();
  if (want("contention")) contention();
  if (want("voices")) voicesUntouched();
  if (want("serials")) serialExhaustion();
  if (want("stress")) stress();

  dispose();
  std::printf("\n%d assertions, %d failures\n", gAssertions, gFailures);
  return gFailures ? 1 : 0;
}
