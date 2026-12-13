// State shared between the mock VST3 plug-in (test/support/vst3_mock_plugin.cpp,
// built as a .vst3 bundle) and the native host test that loads it
// (test/support/vst3_host_checks.h). The test reaches it through the
// plug-in's exported mockVst3State().

#ifndef VST3_MOCK_PLUGIN_H
#define VST3_MOCK_PLUGIN_H

#include <atomic>
#include <cstdint>

namespace vst3mock {

constexpr int kParamCount = 300;
// Level an instrument renders, and the garbage a failing process() leaves in
// its outputs.
constexpr float kInstrumentLevel = 0.25f;
constexpr float kGarbage = 9.0f;

struct State {
  std::atomic<double> setupSampleRate{0.0};
  std::atomic<int> setupMaxBlock{0};
  // fork: for soloud_vst3Reset() and flushIdleParamChanges().
  std::atomic<int> setupMode{-1};
  std::atomic<int> active{0};
  std::atomic<int> processing{0};
  std::atomic<int> deactivations{0};
  std::atomic<bool> failActivate{false};
  std::atomic<bool> throwInActivate{false};
  std::atomic<bool> throwInStart{false}; // setProcessing(true)
  std::atomic<long> emptyProcessCalls{0};
  std::atomic<double> contextSampleRate{0.0};
  // setProcessing() or setActive(false) on a plug-in that is not active.
  std::atomic<int> lifecycleErrors{0};
  std::atomic<long> processCalls{0};
  // process() writes kGarbage into its outputs and returns kResultFalse.
  std::atomic<bool> failProcess{false};
  std::atomic<int> stateResult{0};
  // Parameter changes handed to process(): the last point of each queue,
  // per parameter id (-1 until one arrives), and totals.
  std::atomic<double> lastValue[kParamCount];
  std::atomic<long> pointsReceived{0};
  std::atomic<int> maxQueuesInBlock{0};

  void reset() {
    setupSampleRate.store(0.0);
    setupMaxBlock.store(0);
    setupMode.store(-1);
    active.store(0);
    processing.store(0);
    deactivations.store(0);
    failActivate.store(false);
    throwInActivate.store(false);
    throwInStart.store(false);
    emptyProcessCalls.store(0);
    contextSampleRate.store(0.0);
    lifecycleErrors.store(0);
    processCalls.store(0);
    failProcess.store(false);
    stateResult.store(0);
    for (auto &v : lastValue) {
      v.store(-1.0);
    }
    pointsReceived.store(0);
    maxQueuesInBlock.store(0);
  }
};

using StateFn = State *(*)();

} // namespace vst3mock

#endif // VST3_MOCK_PLUGIN_H
