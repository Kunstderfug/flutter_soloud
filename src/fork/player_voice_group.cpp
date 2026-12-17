// Player::scheduleVoiceGroupStartAt, the fork's one-deadline voice-group
// start, and Player::handoffVoiceGroups. Kept out of the upstream
// src/player.cpp; declared in player_fork_methods.inc. The engine side is
// src/soloud/src/core/soloud_core_voicegroup_start.cpp and
// soloud_core_voicegroup_handoff.cpp.
#include "../player.h"

#include "../audiobuffer/audiobuffer.h"
#include "../audiobuffer/pull_buffer_stream.h"

// The FFI enum must mirror SoLoud's result codes value for value.
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_SUCCESS) ==
    voiceGroupStartSuccess);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_BACKEND_NOT_INITIALIZED) ==
    voiceGroupStartBackendNotInitialized);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_INVALID_INPUT) ==
    voiceGroupStartInvalidInput);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_INVALID_GROUP) ==
    voiceGroupStartInvalidGroup);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_MEMBER_COUNT_MISMATCH) ==
    voiceGroupStartMemberCountMismatch);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_INVALID_MAIN) ==
    voiceGroupStartInvalidMain);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_INVALID_MEMBER) ==
    voiceGroupStartInvalidMember);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_MEMBER_NOT_PAUSED) ==
    voiceGroupStartMemberNotPaused);
static_assert(
    static_cast<int>(SoLoud::VOICE_GROUP_START_DEADLINE_REACHED) ==
    voiceGroupStartDeadlineReached);

VoiceGroupStartResult Player::scheduleVoiceGroupStartAt(
    SoLoud::handle voiceGroupHandle,
    SoLoud::handle requiredMainHandle,
    int expectedMemberCount,
    double engineDeadline)
{
    return static_cast<VoiceGroupStartResult>(
        soloud.scheduleVoiceGroupStartAt(
            voiceGroupHandle,
            requiredMainHandle,
            expectedMemberCount,
            engineDeadline));
}

PlayerErrors Player::handoffVoiceGroups(const SoLoud::handle *outgoing,
                                        unsigned int outgoingCount,
                                        const SoLoud::handle *incoming,
                                        unsigned int incomingCount,
                                        double fadeTime)
{
    if (!mInited.load(std::memory_order_acquire) ||
        !mLifecycleRequestsAccepted.load(std::memory_order_acquire))
        return backendNotInited;

    {
        // As applyPauseState(): a delivery to a stream checks the engine pause
        // and the user's flag under sounds_mutex, and must not see one of them
        // changed without the other.
        std::lock_guard<std::recursive_mutex> streams(sounds_mutex);

        // A fade out needs a running mixer; without one nothing is heard, and
        // the pause at its end would wait for the device.
        switch (soloud.handoffVoiceGroups(
            outgoing, outgoingCount, incoming, incomingCount, fadeTime,
            getAudioDeviceState() == audioDeviceStarted))
        {
        case SoLoud::VOICE_GROUP_HANDOFF_SUCCESS:
            break;
        case SoLoud::VOICE_GROUP_HANDOFF_BACKEND_NOT_INITIALIZED:
            return backendNotInited;
        case SoLoud::VOICE_GROUP_HANDOFF_OUTGOING_ENDED:
        case SoLoud::VOICE_GROUP_HANDOFF_INCOMING_NOT_FOUND:
            return soundHandleNotFound;
        case SoLoud::VOICE_GROUP_HANDOFF_INVALID_INPUT:
        case SoLoud::VOICE_GROUP_HANDOFF_INCOMING_NOT_READY:
            return invalidParameter;
        }

        // The voices have changed: nothing from here on may report a failure.
        auto record = [this](SoLoud::handle member, bool pause) noexcept {
            try
            {
                ActiveSound *s = findByHandle(member);
                if (s == nullptr)
                    return;
                for (auto &voice : s->handle)
                {
                    if (voice.handle == member)
                    {
                        voice.isUserPaused = pause;
                        break;
                    }
                }
                // A mixer pause made before the handoff no longer applies.
                if (s->soundType == SoundType::TYPE_BUFFER_STREAM)
                    static_cast<SoLoud::BufferStream *>(s->sound.get())
                        ->takeBufferingPause(member);
                else if (s->soundType == SoundType::TYPE_PULL_BUFFER_STREAM)
                    static_cast<SoLoud::PullBufferStream *>(s->sound.get())
                        ->takeBufferingPause();
            }
            catch (...)
            {
            }
        };
        for (unsigned int i = 0; i < outgoingCount; ++i)
            record(outgoing[i], true);
        for (unsigned int i = 0; i < incomingCount; ++i)
            record(incoming[i], false);
    }

    // Queues the device start, outside the locks: see applyPauseState().
    try
    {
        resumeEngine();
    }
    catch (...)
    {
    }
    return noError;
}
