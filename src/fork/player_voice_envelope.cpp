// Player::setVoiceEnvelope and Player::clearVoiceEnvelope, the fork's
// sample-accurate clip gain, fades and loop-boundary ramps of one voice. Kept
// out of the upstream src/player.cpp; declared in player_fork_methods.inc. The
// engine side is src/soloud/include/soloud_fork_voice_envelope.h and
// src/soloud/src/core/soloud_core_voice_envelope.cpp.
#include "../player.h"

static PlayerErrors envelopeError(SoLoud::result result)
{
    switch (result)
    {
    case SoLoud::SO_NO_ERROR:
        return noError;
    case SoLoud::INVALID_PARAMETER:
        return invalidParameter;
    case SoLoud::FILE_NOT_FOUND:
        return soundHandleNotFound;
    default:
        return unknownError;
    }
}

PlayerErrors Player::setVoiceEnvelope(SoLoud::handle handle,
                                      const SoLoud::VoiceEnvelope &envelope)
{
    if (!mInited.load(std::memory_order_acquire))
        return backendNotInited;
    return envelopeError(soloud.setVoiceEnvelope(handle, &envelope));
}

PlayerErrors Player::clearVoiceEnvelope(SoLoud::handle handle)
{
    if (!mInited.load(std::memory_order_acquire))
        return backendNotInited;
    return envelopeError(soloud.setVoiceEnvelope(handle, nullptr));
}
