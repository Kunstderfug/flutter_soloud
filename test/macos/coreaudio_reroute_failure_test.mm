// fork: the output captureMonitorState() reports while miniaudio moves the
// engine to a new default output by itself, and when it cannot. miniaudio
// gives up the old output first, and reports the move only once the new one is
// open, or never if that fails.
//
// The engine plays silence on the Mac's default output through the real
// CoreAudio backend, and the test calls miniaudio's listener for a new default
// output itself. The Mac's audio settings are not touched.
//
// Build & run with test/macos/coreaudio_reroute_failure_test.sh.

// The backend itself, to reach its device and its CoreAudio functions.
#include "../../src/soloud_miniaudio_objc.mm"

#include "../support/coreaudio_test_devices.h"
#include "../support/engine_ffi.h"

using namespace enginetest;

struct MonitorState {
    uint64_t generation = 0;
    unsigned int enabled = 0;
    AudioObjectID device = 0;
};

static MonitorState monitorState() {
    MonitorState now;
    float volume = 0;
    ET_CHECK(getCaptureMonitorState(&now.generation, &now.enabled, &volume, &now.device) == noError, "state read");
    return now;
}

static ma_AudioOutputUnitStop_proc gRealStop = nullptr;
static ma_AudioComponentInstanceNew_proc gRealNew = nullptr;
static bool gFailNew = false;
static int gStops = 0, gNews = 0;
static MonitorState gAtStop, gAtNew;

static OSStatus stopSeen(AudioUnit unit) {
    ++gStops;
    gAtStop = monitorState();
    return gRealStop(unit);
}

static OSStatus newSeen(AudioComponent component, AudioComponentInstance *instance) {
    ++gNews;
    gAtNew = monitorState();
    return gFailNew ? kAudioUnitErr_FailedInitialization : gRealNew(component, instance);
}

// As CoreAudio calls it, on a thread of its own.
static void defaultOutputChanged(bool fail) {
    gFailNew = fail;
    gStops = gNews = 0;
    std::thread([] {
        const AudioObjectPropertyAddress address = {kAudioHardwarePropertyDefaultOutputDevice,
                                                    kAudioObjectPropertyScopeGlobal, 0};
        ma_default_device_changed__coreaudio(kAudioObjectSystemObject, 1, &address, nullptr);
    }).join();
    gFailNew = false;
}

static bool initOnDefault() {
    prepareEngineInit(-1);
    setDartEventCallback(onVoiceEnded, onFileLoaded, onStateChanged, -1);
    if (initEngine(-1, 44100, 2048, 2, 0, 0, 0) != noError) return false;
    // Under the engine's own hook, which must have run first.
    gRealStop = SoLoud::gAudioOutputUnitStop;
    SoLoud::gAudioOutputUnitStop = stopSeen;
    gRealNew = (ma_AudioComponentInstanceNew_proc)SoLoud::context.coreaudio.AudioComponentInstanceNew;
    SoLoud::context.coreaudio.AudioComponentInstanceNew = (ma_proc)newSeen;
    return true;
}

static void checkGivenUp(const MonitorState &before) {
    ET_CHECK(gStops == 1 && gAtStop.device == 0, "no output once the old one is being stopped (%u)", gAtStop.device);
    ET_CHECK(gNews == 1 && gAtNew.device == 0, "no output while the new one is opened (%u)", gAtNew.device);
    ET_CHECK(gAtNew.generation == before.generation, "still in the same generation");
}

int main(int argc, char **argv) {
    parseArgs(argc, argv);
    @autoreleasepool {
        const AudioObjectID output = catest::defaultOutput();
        if (output == kAudioObjectUnknown) {
            std::printf("SKIPPED: no output device\n");
            return 0;
        }

        std::printf("[case] the reroute succeeds\n");
        ET_CHECK(initOnDefault(), "init on the default output");
        MonitorState before = monitorState();
        ET_CHECK(before.device == output, "the default output is reported");
        defaultOutputChanged(false);
        checkGivenUp(before);
        MonitorState now = monitorState();
        ET_CHECK(now.device == output && now.generation > before.generation, "the new output, in a new generation");

        std::printf("[case] the engine stops the device itself\n");
        gStops = 0;
        ET_CHECK(stopAudioDevice(1) == noError, "stopped");
        ET_CHECK(gStops == 1, "through CoreAudio");
        ET_CHECK(monitorState().device == output, "the output is still open, and reported");
        ET_CHECK(startAudioDevice() == noError && monitorState().device == output, "started again");

        std::printf("[case] the reroute fails\n");
        before = monitorState();
        defaultOutputChanged(true);
        checkGivenUp(before);
        sleepMs(300);
        now = monitorState();
        ET_CHECK(now.device == 0, "no output afterwards (%u)", now.device);
        ET_CHECK(now.generation == before.generation, "nothing else changed");
        {
            // As an operation that opened the device just before would.
            const CaptureMonitor::OutputReplacement replacement;
            SoLoud::adoptOpenedOutput();
        }
        ET_CHECK(monitorState().device == 0, "the old output is not adopted again");
        before = monitorState();
        ET_CHECK(changeDevice(-1) == noError, "changeDevice(default)");
        now = monitorState();
        ET_CHECK(now.device == output && now.generation > before.generation, "the output opened then");

        std::printf("[case] the next reroute after a failed one succeeds\n");
        defaultOutputChanged(true);
        ET_CHECK(monitorState().device == 0, "no output");
        defaultOutputChanged(false);
        ET_CHECK(monitorState().device == output, "the new output");

        std::printf("[case] the engine is closed after a failed one\n");
        defaultOutputChanged(true);
        dispose();
        ET_CHECK(monitorState().device == 0, "no output");
        ET_CHECK(initOnDefault() && monitorState().device == output, "init reports the output again");
        dispose();
        ET_CHECK(monitorState().device == 0, "no output after deinit");
    }
    return finish("CoreAudio reroute failure");
}
