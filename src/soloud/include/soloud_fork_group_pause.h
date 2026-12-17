// fork: A ticking muted group member must consume through its audible peer's
// pause ramp. Single voices, silent groups and voices not being read retain
// their immediate pause. Called only with the engine audio mutex held.
#ifndef SOLOUD_FORK_GROUP_PAUSE_H
#define SOLOUD_FORK_GROUP_PAUSE_H

#include "soloud.h"

namespace SoLoud {
struct ForkGroupPause {
    time samples = 0;
    bool ticking[VOICE_COUNT] = {};
};

inline ForkGroupPause forkGroupPause(Soloud& engine, const handle* group,
                                     time fadeTime) {
    ForkGroupPause result;
    if (group == nullptr) return result;
    bool mixed[VOICE_COUNT] = {};
    for (unsigned i = 0; i < engine.mActiveVoiceCount; ++i)
        mixed[engine.mActiveVoice[i]] = true;
    for (const handle* h = group; *h; ++h) {
        const int slot = engine.getVoiceFromHandle_internal(*h);
        if (slot < 0 || !mixed[slot]) continue;
        const AudioSourceInstance* voice = engine.mVoice[slot];
        if ((voice->mFlags & AudioSourceInstance::PAUSED) ||
            voice->mDelaySamples != 0 || !(voice->mStreamTime > 0) ||
            voice->mDeclickAction == AudioSourceInstance::DECLICK_STOP ||
            voice->mDeclickAction == AudioSourceInstance::DECLICK_STARVED)
            continue;
        unsigned bus = voice->mBusHandle;
        unsigned depth = 0;
        for (; bus != 0 && depth < VOICE_COUNT; ++depth) {
            const int parent = engine.getVoiceFromHandle_internal(bus);
            if (parent < 0 || !mixed[parent] ||
                (engine.mVoice[parent]->mFlags &
                 (AudioSourceInstance::PAUSED | AudioSourceInstance::INAUDIBLE)))
                break;
            bus = engine.mVoice[parent]->mBusHandle;
        }
        if (bus != 0) continue;
        // A zero-volume 2D voice is still read. Only a voice marked
        // INAUDIBLE needs INAUDIBLE_TICK to keep consuming its source.
        result.ticking[slot] =
            (voice->mFlags & (AudioSourceInstance::INAUDIBLE |
                              AudioSourceInstance::INAUDIBLE_TICK)) !=
            AudioSourceInstance::INAUDIBLE;
        if (!engine.isVoiceHeard_internal(slot)) continue;
        time samples = engine.declickSamples_internal(slot, 0.0f, fadeTime);
        const time left = (time)voice->mDeclickDelaySamples +
                          (time)voice->mDeclickSamplesLeft;
        if (voice->goesToPause() && left < samples) samples = left;
        if (samples > result.samples) result.samples = samples;
    }
    return result;
}
} // namespace SoLoud
#endif
