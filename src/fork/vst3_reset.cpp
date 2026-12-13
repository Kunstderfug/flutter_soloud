// The fork's additions to the VST3 host (src/vst3/vst3_host.*): clearing a
// plugin between uses without unloading it, and delivering edits made while no
// audio runs. Kept out of the upstream host file so merges touch fewer lines.
// Without SOLOUD_ENABLE_VST3 only the inert export is compiled.
#include "fork_bindings.h"

#ifdef SOLOUD_ENABLE_VST3
#include "../vst3/vst3_host.h"

#include <chrono>

namespace SoLoud {

namespace {
// A plugin that has processed no block for this long counts as idle, as in
// the CLAP host. A heuristic: if audio does start meanwhile, one block passes
// dry.
constexpr int64_t kIdleNs = 200'000'000;
} // namespace

int64_t Vst3PluginInstance::nowNs() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool Vst3PluginInstance::reset(bool offline) {
  // The audio thread only try-locks this: a block that comes meanwhile passes
  // dry.
  std::lock_guard<std::mutex> lock(mProcessMutex);
  if (mIsShutdown.load() || !mProcessor || !mComponent) {
    return false;
  }
  // Already off when an earlier reset could not turn the plugin back on.
  if (mIsProcessing.exchange(false, std::memory_order_acq_rel)) {
    mProcessor->setProcessing(false);
    mComponent->setActive(false);
  }

  Steinberg::Vst::ProcessSetup setup{};
  setup.processMode =
      offline ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
  setup.symbolicSampleSize = Steinberg::Vst::kSample32;
  setup.maxSamplesPerBlock = static_cast<Steinberg::int32>(mMaxBlockSize);
  setup.sampleRate = static_cast<Steinberg::Vst::SampleRate>(mSampleRate);
  // A plugin may refuse a mode; it then keeps the setup it had, which still
  // processes correctly.
  if (mProcessor->setupProcessing(setup) == Steinberg::kResultOk) {
    mProcessData.processMode = setup.processMode;
  }

  if (mComponent->setActive(true) != Steinberg::kResultOk) {
    return false;
  }
  // kNotImplemented is a valid answer, as in initialize().
  try {
    mProcessor->setProcessing(true);
  } catch (...) {
    // Back to off, so the next reset starts from a state it knows.
    mComponent->setActive(false);
    return false;
  }
  mContinuousSamples = 0;
  // Idle from here on: an edit made right after the last block is flushed.
  mLastProcessNs.store(0, std::memory_order_release);
  mIsProcessing.store(true, std::memory_order_release);
  return true;
}

void Vst3PluginInstance::flushIdleParamChanges() {
  if (mPendingParamQueue.empty() ||
      nowNs() - mLastProcessNs.load(std::memory_order_acquire) < kIdleNs) {
    return;
  }
  std::lock_guard<std::mutex> lock(mProcessMutex);
  if (!mIsProcessing.load(std::memory_order_acquire) || !mProcessor) {
    return;
  }
  // A process call without samples or buffers only delivers parameters.
  // Its sample rate must be valid before the first block too.
  mProcessContext.sampleRate = static_cast<double>(mSampleRate);
  Steinberg::Vst::ProcessData data = mProcessData;
  data.numSamples = 0;
  data.numInputs = 0;
  data.numOutputs = 0;
  data.inputs = nullptr;
  data.outputs = nullptr;
  while (!mPendingParamQueue.empty()) {
    mInputParamChanges.clear();
    mOutputParamChanges.clear();
    mInputEvents.clear();
    drainPendingParamChanges(PreallocatedParameterChanges::kMaxQueues);
    try {
      mProcessor->process(data);
    } catch (...) {
      // The plugin's own failure: the state is saved without this edit.
    }
  }
  mInputParamChanges.clear();
}

} // namespace SoLoud
#endif // SOLOUD_ENABLE_VST3

#ifndef __EMSCRIPTEN__
extern "C" {

FFI_PLUGIN_EXPORT enum PlayerErrors soloud_vst3Reset(int pluginHandle,
                                                     int offline) {
#ifdef SOLOUD_ENABLE_VST3
  auto plugin = SoLoud::Vst3HostManager::instance().getPlugin(pluginHandle);
  if (plugin == nullptr) {
    return invalidParameter;
  }
  try {
    return plugin->reset(offline != 0) ? noError : unknownError;
  } catch (...) { // thrown by the plugin; nothing may leave an export
    return unknownError;
  }
#else
  (void)pluginHandle;
  (void)offline;
  return notImplemented;
#endif
}

} // extern "C"
#endif // __EMSCRIPTEN__
