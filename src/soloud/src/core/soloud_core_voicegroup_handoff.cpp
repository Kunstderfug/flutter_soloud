/*
SoLoud audio engine
Copyright (c) 2013-2015 Jari Komppa

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

   1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
   distribution.
*/

// flutter_soloud fork addition (not in SoLoud or upstream flutter_soloud):
// Soloud::handoffVoiceGroups, declared in soloud.h.

#include "soloud.h"
#include "soloud_fork_group_pause.h"

#include <cmath>

namespace SoLoud
{
	namespace
	{
		bool isVoiceHandle(handle aHandle)
		{
			return (aHandle & 0xfffff000) != 0xfffff000 &&
				(aHandle & 0xfff) != 0 &&
				(aHandle & 0xfff) <= VOICE_COUNT;
		}

		bool contains(const handle *aHandles, unsigned int aCount, handle aHandle)
		{
			for (unsigned int i = 0; i < aCount; i++)
			{
				if (aHandles[i] == aHandle)
					return true;
			}
			return false;
		}
	}

	VoiceGroupHandoffResult Soloud::handoffVoiceGroups(
		const handle *aOutgoing,
		unsigned int aOutgoingCount,
		const handle *aIncoming,
		unsigned int aIncomingCount,
		time aFadeTime,
		bool aFadeOut)
	{
		if (aOutgoing == NULL || aIncoming == NULL ||
			aOutgoingCount == 0 || aOutgoingCount > VOICE_GROUP_HANDOFF_MAX_HANDLES ||
			aIncomingCount == 0 || aIncomingCount > VOICE_GROUP_HANDOFF_MAX_HANDLES ||
			!std::isfinite(aFadeTime) || aFadeTime < 0)
			return VOICE_GROUP_HANDOFF_INVALID_INPUT;
		for (unsigned int i = 0; i < aOutgoingCount; i++)
		{
			if (!isVoiceHandle(aOutgoing[i]) || contains(aOutgoing, i, aOutgoing[i]))
				return VOICE_GROUP_HANDOFF_INVALID_INPUT;
		}
		for (unsigned int i = 0; i < aIncomingCount; i++)
		{
			if (!isVoiceHandle(aIncoming[i]) || contains(aIncoming, i, aIncoming[i]) ||
				contains(aOutgoing, aOutgoingCount, aIncoming[i]))
				return VOICE_GROUP_HANDOFF_INVALID_INPUT;
		}

		lockAudioMutex_internal();
		if (mSamplerate == 0)
		{
			unlockAudioMutex_internal();
			return VOICE_GROUP_HANDOFF_BACKEND_NOT_INITIALIZED;
		}

		// Null-terminated, as forkGroupPause() reads it. Voices that ended by
		// themselves are left out.
		handle outgoing[VOICE_GROUP_HANDOFF_MAX_HANDLES + 1];
		unsigned int outgoingCount = 0;
		for (unsigned int i = 0; i < aOutgoingCount; i++)
		{
			const int voice = getVoiceFromHandle_internal(aOutgoing[i]);
			if (voice >= 0 && mVoice[voice]->mDeclickAction != AudioSourceInstance::DECLICK_STOP)
				outgoing[outgoingCount++] = aOutgoing[i];
		}
		outgoing[outgoingCount] = 0;
		if (outgoingCount == 0)
		{
			unlockAudioMutex_internal();
			return VOICE_GROUP_HANDOFF_OUTGOING_ENDED;
		}

		unsigned int incoming[VOICE_GROUP_HANDOFF_MAX_HANDLES];
		for (unsigned int i = 0; i < aIncomingCount; i++)
		{
			const int slot = getVoiceFromHandle_internal(aIncoming[i]);
			if (slot < 0)
			{
				unlockAudioMutex_internal();
				return VOICE_GROUP_HANDOFF_INCOMING_NOT_FOUND;
			}
			const AudioSourceInstance *voice = mVoice[slot];
			// A voice that is still fading to its pause is being heard.
			if (!(voice->mFlags & AudioSourceInstance::PAUSED) ||
				voice->mDeclickAction == AudioSourceInstance::DECLICK_STOP ||
				voice->mDelaySamples != 0 ||
				voice->mStopSamplesLeft >= 0 ||
				voice->mStopScheduler.mActive != 0 ||
				voice->mPauseScheduler.mActive != 0)
			{
				unlockAudioMutex_internal();
				return VOICE_GROUP_HANDOFF_INCOMING_NOT_READY;
			}
			incoming[i] = (unsigned int)slot;
		}

		// Nothing below can fail. The mixer takes the same lock, so every ramp
		// starts with the same block, whether the voices are on a bus that is
		// about to refill or not. The group ramp reads the active list, which
		// a pause or a release makes out of date: it goes first.
		const time fadeOut = aFadeOut ? aFadeTime : 0;
		const ForkGroupPause pause = forkGroupPause(*this, outgoing, fadeOut);
		for (unsigned int i = 0; i < outgoingCount; i++)
		{
			const int voice = getVoiceFromHandle_internal(outgoing[i]);
			// Not retroactive: with audio rendered ahead, a pause at the
			// playhead would leave a gap before the release, which is heard
			// from the write head.
			setVoicePauseWithFade_internal(voice, true, fadeOut, pause.ticking[voice] ? pause.samples : 0, false);
		}
		for (unsigned int i = 0; i < aIncomingCount; i++)
			setVoicePauseWithFade_internal(incoming[i], false, aFadeTime, 0, false);

		unlockAudioMutex_internal();
		return VOICE_GROUP_HANDOFF_SUCCESS;
	}
}
