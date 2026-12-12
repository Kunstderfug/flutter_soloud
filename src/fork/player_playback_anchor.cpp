// Player::getPlaybackAnchors and Player::seekPrecise, the fork's exact
// played-position reading, and Player::setLoopGap. Kept out of the upstream
// src/player.cpp; declared in player_fork_methods.inc. The engine side is
// src/soloud/src/core/soloud_core_playback_anchor.cpp and, for the gap,
// soloud_core_looping.cpp and soloud_fork_playback.h.
#include "../player.h"

#include <cmath>

// The FFI enum must mirror SoLoud's states value for value.
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_OK) == playbackAnchorOk);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_DELAYED) ==
              playbackAnchorDelayed);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_PAUSED) ==
              playbackAnchorPaused);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_NOT_PLAYING) ==
              playbackAnchorNotPlaying);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_NOT_FOUND) ==
              playbackAnchorNotFound);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_RENDER_AHEAD) ==
              playbackAnchorRenderAhead);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_INEXACT) ==
              playbackAnchorInexact);
static_assert(static_cast<int>(SoLoud::PLAYBACK_ANCHOR_UNSUPPORTED) ==
              playbackAnchorUnsupported);

PlayerErrors Player::getPlaybackAnchors(const SoLoud::handle *handles,
                                        unsigned int count,
                                        double *engineTime,
                                        double *values,
                                        int *states)
{
    if (!mInited.load(std::memory_order_acquire))
        return backendNotInited;
    if (handles == nullptr || engineTime == nullptr || values == nullptr ||
        states == nullptr)
        return nullPointer;
    if (count == 0 || count > SoLoud::PLAYBACK_ANCHOR_MAX_HANDLES)
        return invalidParameter;

    SoLoud::time time = 0;
    SoLoud::result result =
        soloud.getPlaybackAnchors(handles, count, &time, values, states);
    switch (result)
    {
    case SoLoud::SO_NO_ERROR:
        *engineTime = time;
        return noError;
    case SoLoud::INVALID_PARAMETER:
        return invalidParameter;
    default:
        return unknownError;
    }
}

PlayerErrors Player::seekPrecise(SoLoud::handle handle, double seconds)
{
    if (!mInited.load(std::memory_order_acquire))
        return backendNotInited;
    if (!std::isfinite(seconds))
        return invalidParameter;
    if (seconds < 0)
        seconds = 0;

    // The same checks as Player::seek.
    ActiveSound *sound = findByHandle(handle);
    bool isGroupHandle = soloud.isVoiceGroup(handle);

    if ((sound == nullptr || sound->soundType == TYPE_SYNTH) && !isGroupHandle)
        return invalidParameter;

    // A BufferStream using `release` buffer type cannot use seek.
    if (sound != nullptr && sound->soundType == SoundType::TYPE_BUFFER_STREAM &&
        static_cast<SoLoud::BufferStream *>(sound->sound.get())
                ->getBufferingType() == BufferingType::RELEASED)
    {
        return bufferStreamWithReleasedBufferTypeCannotBeSeeked;
    }

    SoLoud::result result = soloud.seek(handle, seconds);
    switch (result)
    {
    case SoLoud::SO_NO_ERROR:
        return noError;
    case SoLoud::INVALID_PARAMETER:
        return invalidParameter;
    case SoLoud::NOT_IMPLEMENTED:
        return notImplemented;
    case SoLoud::OUT_OF_MEMORY:
        return outOfMemory;
    default:
        return unknownError;
    }
}

PlayerErrors Player::setLoopGap(SoLoud::handle handle, double seconds)
{
    if (!mInited.load(std::memory_order_acquire))
        return backendNotInited;
    if (!std::isfinite(seconds))
        return invalidParameter;
    // Clamps, and skips voices that have ended, as the other loop setters do.
    soloud.setLoopGap(handle, seconds);
    return noError;
}
