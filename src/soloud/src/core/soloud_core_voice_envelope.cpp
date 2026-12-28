// fork: installing and clearing the envelope of a voice (see
// soloud_fork_voice_envelope.h). The mixer applies it in mixBus_internal().
#include "soloud.h"

namespace SoLoud
{
	result Soloud::setVoiceEnvelope(handle aVoiceHandle, const VoiceEnvelope *aEnvelope)
	{
		// A group handle would silently mean its first voice.
		if ((aEnvelope != NULL && !aEnvelope->isValid()) || (aVoiceHandle & 0xfffff000) == 0xfffff000)
			return INVALID_PARAMETER;
		lockAudioMutex_internal();
		const int ch = getVoiceFromHandle_internal(aVoiceHandle);
		if (ch != -1)
		{
			// Only the envelope: the voice keeps its place in it. A rollback
			// of the render-ahead ring never restores an older envelope, so
			// voiceStateChanged_internal() is not needed.
			mVoice[ch]->mHasEnvelope = aEnvelope != NULL;
			if (aEnvelope != NULL)
				mVoice[ch]->mEnvelope = *aEnvelope;
		}
		unlockAudioMutex_internal();
		return ch != -1 ? SO_NO_ERROR : FILE_NOT_FOUND;
	}
}
