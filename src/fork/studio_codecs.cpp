// The Studio file codec exports declared in fork_bindings.h: thin wrappers over
// the encoders and the decoder in src/capture/. They touch neither the engine
// nor an audio device, so any isolate may call them. Not compiled for the web,
// which has no files.
#include "fork_bindings.h"

#ifndef __EMSCRIPTEN__
#include "../capture/flac_file_encoder.h"
#include "../capture/opus_file_decoder.h"
#include "../capture/opus_file_encoder.h"
#include "../capture/studio_file.h"
#include "../capture/wav_file.h"

#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
  constexpr uint32_t chunkFrames = 4096;

  // One open decoder. The lock keeps a read and a close from overlapping.
  struct DecoderEntry
  {
    std::mutex mutex;
    OpusFileDecoder decoder;
    uint32_t channels = 0;
  };

  std::mutex registryMutex;
  std::unordered_map<uint64_t, std::shared_ptr<DecoderEntry>> registry;
  uint64_t nextHandle = 1;

  // No C++ exception may leave an export.
  template <typename Function>
  StudioCodecResult guarded(Function function)
  {
    try
    {
      return function();
    }
    catch (const std::bad_alloc &)
    {
      return studioCodecResourceLimit;
    }
    catch (const std::length_error &)
    {
      return studioCodecResourceLimit;
    }
    catch (...)
    {
      return studioCodecIoError;
    }
  }

  bool usablePath(const char *path)
  {
    return path != nullptr && path[0] != 0;
  }

  // Runs [encoder], already open on [outputPath], over the whole WAV. The
  // output is complete or gone.
  template <typename Encoder>
  StudioCodecResult encodeAll(CaptureWavReader &reader, Encoder &encoder,
                              const std::string &outputPath)
  {
    StudioCodecResult result = guarded([&]
    {
      std::vector<int32_t> samples(
          static_cast<size_t>(chunkFrames) * reader.channels());
      while (true)
      {
        uint32_t frames = 0;
        const StudioCodecResult readResult =
            reader.read(samples.data(), chunkFrames, &frames);
        if (readResult != studioCodecOk)
          return readResult;
        if (frames == 0)
          return encoder.finish();
        const StudioCodecResult encodeResult =
            encoder.encode(samples.data(), frames);
        if (encodeResult != studioCodecOk)
          return encodeResult;
      }
    });
    if (result != studioCodecOk)
    {
      // Closes the file first: Windows does not delete open files.
      guarded([&] { return encoder.finish(); });
      removeStudioFile(outputPath);
    }
    return result;
  }
} // namespace

extern "C"
{
  FFI_PLUGIN_EXPORT enum StudioCodecResult studioEncodeWavToFlac(
      const char *wavPath, const char *flacPath, uint32_t bitsPerSample)
  {
    return guarded([&]
    {
      if (!usablePath(wavPath) || !usablePath(flacPath) ||
          std::string(wavPath) == flacPath)
        return studioCodecInvalidArgument;
#ifdef NO_XIPH_LIBS
      (void)bitsPerSample;
      return studioCodecUnsupported;
#else
      if (bitsPerSample != 24)
        return studioCodecUnsupported;
      CaptureWavReader reader;
      StudioCodecResult result = reader.open(wavPath);
      if (result != studioCodecOk)
        return result;
      FlacFileEncoder encoder;
      result = encoder.open(flacPath, reader.sampleRate(), reader.channels(),
                            bitsPerSample);
      if (result != studioCodecOk)
        return result;
      return encodeAll(reader, encoder, flacPath);
#endif
    });
  }

  FFI_PLUGIN_EXPORT enum StudioCodecResult studioEncodeWavToOpus(
      const char *wavPath, const char *opusPath, uint32_t bitrate)
  {
    return guarded([&]
    {
      if (!usablePath(wavPath) || !usablePath(opusPath) ||
          std::string(wavPath) == opusPath)
        return studioCodecInvalidArgument;
#ifdef NO_XIPH_LIBS
      (void)bitrate;
      return studioCodecUnsupported;
#else
      if (!OpusFileEncoder::supportsBitrate(bitrate))
        return studioCodecUnsupported;
      CaptureWavReader reader;
      StudioCodecResult result = reader.open(wavPath);
      if (result != studioCodecOk)
        return result;
      if (reader.sampleRate() != studioOpusSampleRate)
        return studioCodecUnsupported;
      OpusFileEncoder encoder;
      result = encoder.open(opusPath, reader.channels(), bitrate);
      if (result != studioCodecOk)
        return result;
      return encodeAll(reader, encoder, opusPath);
#endif
    });
  }

  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderOpen(
      const char *path, uint64_t *outHandle, StudioOpusInfo *outInfo)
  {
    return guarded([&]
    {
      if (outHandle == nullptr || outInfo == nullptr || !usablePath(path))
        return studioCodecInvalidArgument;
      *outHandle = 0;
      auto entry = std::make_shared<DecoderEntry>();
      StudioOpusInfo info{};
      const StudioCodecResult result = entry->decoder.open(path, &info);
      if (result != studioCodecOk)
        return result;
      entry->channels = info.channels;
      std::lock_guard<std::mutex> lock(registryMutex);
      registry.emplace(nextHandle, entry);
      *outHandle = nextHandle++;
      *outInfo = info;
      return studioCodecOk;
    });
  }

  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderRead(
      uint64_t handle, float *outSamples, uint32_t maxFrames,
      uint32_t *outFrames)
  {
    return guarded([&]
    {
      if (outFrames == nullptr || outSamples == nullptr || maxFrames == 0)
        return studioCodecInvalidArgument;
      *outFrames = 0;
      std::shared_ptr<DecoderEntry> entry;
      {
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto found = registry.find(handle);
        if (found == registry.end())
          return studioCodecInvalidArgument;
        entry = found->second;
      }
      std::lock_guard<std::mutex> lock(entry->mutex);
      return entry->decoder.read(outSamples, maxFrames, outFrames);
    });
  }

  FFI_PLUGIN_EXPORT enum StudioCodecResult studioOpusDecoderClose(
      uint64_t handle)
  {
    return guarded([&]
    {
      std::shared_ptr<DecoderEntry> entry;
      {
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto found = registry.find(handle);
        if (found == registry.end())
          return studioCodecOk;
        entry = std::move(found->second);
        registry.erase(found);
      }
      std::lock_guard<std::mutex> lock(entry->mutex);
      return studioCodecOk;
    });
  }

  FFI_PLUGIN_EXPORT enum StudioCodecResult studioCountOpusFrames(
      const char *path, StudioOpusInfo *outInfo)
  {
    return guarded([&]
    {
      if (outInfo == nullptr || !usablePath(path))
        return studioCodecInvalidArgument;
      OpusFileDecoder decoder;
      StudioOpusInfo info{};
      StudioCodecResult result = decoder.open(path, &info);
      if (result != studioCodecOk)
        return result;
      std::vector<float> samples(
          static_cast<size_t>(chunkFrames) * info.channels);
      uint64_t playable = 0;
      while (true)
      {
        uint32_t frames = 0;
        result = decoder.read(samples.data(), chunkFrames, &frames);
        if (result != studioCodecOk)
          return result;
        if (frames == 0)
          break;
        playable += frames;
      }
      if (playable != info.playableFrames ||
          decoder.rawDecodedFrames() != info.rawDecodedFrames)
        return studioCodecDamagedAudio;
      *outInfo = info;
      return studioCodecOk;
    });
  }
}
#endif // __EMSCRIPTEN__
