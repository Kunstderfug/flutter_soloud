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
// Soloud::getPlaybackAnchors, declared in soloud.h, plus the two source hooks
// it reads (WavInstance::fork_getSourceCursor, BusInstance::fork_busPassInfo)
// and the pass lookup shared with scheduleVoiceGroupStartAt.
//
// An anchor says which source frame a voice outputs next and when that frame
// is heard: F0 is the next source frame the mixer has not read yet, and the
// anchor time is the engine time of the output that carries F0. Everything is
// read from the mixer state as it stands between two mixes, under one hold of
// the audio mutex, and follows mixBus_internal step by step:
//   delay outputs first, then the block loop; a new block is read when the
//   leftover count is 0; the offset carries into the new block; the
//   resampler outputs source position p (fixed point, within the block) as
//   the frame lag(resampler) positions before it.
// Voices on a bus are mixed when the bus voice reads its next block, so their
// pass starts when the bus voice's next unread frame is heard. That is exact
// only when the bus voice itself steps by exactly one frame per output, on
// whole frames.

#include "soloud.h"
#include "soloud_bus.h"
#include "soloud_wav.h"
#include "soloud_fork_playback.h"

#include <cmath>
#include <limits>

namespace SoLoud
{
	bool WavInstance::fork_getSourceCursor(uint64_t &aFrame, uint64_t &aLength) const
	{
		// A repeating voice mixes several passes and has no single read cursor.
		if (!mParent || !mParent->mData || mRepeat.isRepeating())
			return false;
		aFrame = mOffset;
		aLength = mParent->mActualSampleCount;
		return true;
	}

	bool BusInstance::fork_busPassInfo(unsigned int aExpectedBusHandle, float &aSamplerate, unsigned int &aResampler) const
	{
		if (!mParent || mParent->mChannelHandle != aExpectedBusHandle)
			return false;
		aSamplerate = mSamplerate;
		aResampler = mParent->mResampler;
		return true;
	}

	namespace fork_playback
	{
		// Bus chains deeper than this are reported inexact.
		static const unsigned int MAX_BUS_DEPTH = 8;

		static const long long BLOCK_FIXED = (long long)SAMPLE_GRANULARITY * FRAC_MUL;

		// Source positions between the one a resampler is given and the frame
		// it outputs at fraction 0.
		static unsigned int resamplerLag(unsigned int aResampler)
		{
			switch (aResampler)
			{
			case Soloud::RESAMPLER_POINT:
				return 0;
			case Soloud::RESAMPLER_CATMULLROM:
				return 2;
			default:
				// The mixer uses linear for every other value.
				return 1;
			}
		}

		ActiveListInfo activeListInfo(const Soloud &aSoloud)
		{
			// The predicate calcActiveVoices_internal uses.
			unsigned int candidates = 0;
			for (unsigned int i = 0; i < aSoloud.mHighestVoice; i++)
			{
				const AudioSourceInstance *v = aSoloud.mVoice[i];
				if (v && (!(v->mFlags & (AudioSourceInstance::INAUDIBLE | AudioSourceInstance::PAUSED)) ||
					(v->mFlags & AudioSourceInstance::INAUDIBLE_TICK)))
				{
					candidates++;
				}
			}
			ActiveListInfo r;
			r.clean = !aSoloud.mActiveVoiceDirty;
			// When every candidate fits, the next mix uses all of them: a
			// clean list already holds exactly them, a dirty one is rebuilt
			// with all of them. When they do not fit, the choice depends on
			// volumes the next mix may change, so nothing is promised.
			r.candidatesFit = candidates <= aSoloud.mMaxActiveVoices;
			return r;
		}

		// A voice as the mixer will see it in pass aPass.
		struct VoiceInPass
		{
			// Engine time of the output that carries the voice's next unread
			// frame (before any "ahead" shift).
			double mAnchorTime;
			// Source frames per engine second.
			double mFrameRate;
			// Fixed-point position of the frame the next output carries,
			// relative to the voice's next unread frame. Negative when the
			// next output is already past it ("ahead").
			long long mTarget;
			unsigned int mStep;
			unsigned int mLag;
			// The offset the voice reads its next output at, within the block
			// it reads it from.
			unsigned int mNextOffset;
		};

		// The rules every voice of the chain obeys. A bus voice (aQueried
		// false) has no cursor, and its filters are shared by every child,
		// so those checks belong to the queried voice only.
		static int voiceInPass(const ActiveListInfo &aList, const AudioSourceInstance *aVoice, const VoicePass &aPass, bool aQueried, VoiceInPass &aOut)
		{
			const unsigned int flags = aVoice->mFlags;
			if (flags & AudioSourceInstance::INAUDIBLE)
			{
				// With the tick flag the mixer runs the voice without its
				// resampler; without it the voice is not mixed at all.
				return (flags & AudioSourceInstance::INAUDIBLE_TICK)
					? PLAYBACK_ANCHOR_INEXACT
					: PLAYBACK_ANCHOR_NOT_PLAYING;
			}
			const bool paused = (flags & AudioSourceInstance::PAUSED) != 0;
			if (paused && !aQueried)
			{
				// A paused bus holds every child.
				return PLAYBACK_ANCHOR_NOT_PLAYING;
			}
			if (flags & AudioSourceInstance::REALTIME_DIRECT)
				return PLAYBACK_ANCHOR_INEXACT;
			if (aVoice->mRelativePlaySpeedFader.mActive > 0 ||
				aVoice->mPauseScheduler.mActive != 0 ||
				aVoice->mStopScheduler.mActive != 0 ||
				aVoice->mStopSamplesLeft >= 0)
			{
				return PLAYBACK_ANCHOR_INEXACT;
			}
			// A paused voice is not in the active list; whether it will be
			// once resumed is not part of its anchor.
			if (!paused)
			{
				if (!aList.candidatesFit)
					return PLAYBACK_ANCHOR_INEXACT;
				// On a clean list an active voice has its buffers; without
				// them the mixer skips it (the must-live overflow). On a
				// dirty list the next mix maps them first.
				if (aList.clean && (aVoice->mResampleData[0] == NULL || aVoice->mResampleData[1] == NULL))
					return PLAYBACK_ANCHOR_INEXACT;
			}
			if (aQueried)
			{
				for (unsigned int j = 0; j < FILTERS_PER_STREAM; j++)
				{
					if (aVoice->mFilter[j] != NULL)
						return PLAYBACK_ANCHOR_INEXACT;
				}
			}

			const unsigned int step = stepFixed(aVoice->mSamplerate, aPass.mSamplerate);
			if (step == 0)
				return PLAYBACK_ANCHOR_NOT_PLAYING;
			const unsigned int lag = resamplerLag(aPass.mResampler);
			const long long offset = aVoice->mSrcOffset;
			long long target;
			unsigned int nextOffset;
			// A stolen channel still has its old leftover count until the next
			// mapResampleBuffers_internal(), which discards that count. Predict
			// the new block, not cached frames whose storage the voice lost.
			if (aVoice->mLeftoverSamples > 0 &&
				aVoice->mResampleData[0] != NULL && aVoice->mResampleData[1] != NULL)
			{
				// The next output still reads the current block, which holds
				// the SAMPLE_GRANULARITY frames before the next unread one.
				target = (SAMPLE_GRANULARITY + (long long)lag) * FRAC_MUL - offset;
				nextOffset = aVoice->mSrcOffset;
			}
			else
			{
				// The next output reads a new block that starts at the next
				// unread frame, at the offset carried into it.
				const long long carried = (offset < BLOCK_FIXED) ? 0 : offset - BLOCK_FIXED;
				target = (long long)lag * FRAC_MUL - carried;
				nextOffset = (unsigned int)carried;
			}

			aOut.mStep = step;
			aOut.mLag = lag;
			aOut.mTarget = target;
			aOut.mNextOffset = nextOffset;
			aOut.mAnchorTime = aPass.mTime +
				((double)aVoice->mDelaySamples + (double)target / (double)step) / aPass.mRate;
			aOut.mFrameRate = aPass.mRate * (double)step / (double)FRAC_MUL;
			if (!std::isfinite(aOut.mAnchorTime) || !(aOut.mFrameRate > 0) || !std::isfinite(aOut.mFrameRate))
				return PLAYBACK_ANCHOR_INEXACT;
			if (paused)
				return PLAYBACK_ANCHOR_PAUSED;
			return aVoice->mDelaySamples > 0 ? PLAYBACK_ANCHOR_DELAYED : PLAYBACK_ANCHOR_OK;
		}

		int resolveVoicePass(const Soloud &aSoloud, const ActiveListInfo &aList, unsigned int aVoice, VoicePass &aPass)
		{
			aPass.mTime = aSoloud.mStreamTime;
			aPass.mRate = (double)aSoloud.mSamplerate;
			aPass.mSamplerate = (float)aSoloud.mSamplerate;
			aPass.mResampler = aSoloud.mResampler;

			// The bus voices above aVoice, nearest first.
			unsigned int chain[MAX_BUS_DEPTH];
			float chainRate[MAX_BUS_DEPTH];
			unsigned int chainResampler[MAX_BUS_DEPTH];
			unsigned int depth = 0;
			unsigned int busHandle = aSoloud.mVoice[aVoice]->mBusHandle;
			while (busHandle != 0)
			{
				// A group handle never names a bus.
				if ((busHandle & 0xfffff000) == 0xfffff000)
					return PLAYBACK_ANCHOR_NOT_FOUND;
				const int bus = aSoloud.getVoiceFromHandle_internal(busHandle);
				if (bus < 0)
					return PLAYBACK_ANCHOR_NOT_FOUND;
				if ((unsigned int)bus == aVoice)
					return PLAYBACK_ANCHOR_NOT_FOUND;
				for (unsigned int i = 0; i < depth; i++)
				{
					if (chain[i] == (unsigned int)bus)
						return PLAYBACK_ANCHOR_NOT_FOUND;
				}
				if (depth == MAX_BUS_DEPTH)
					return PLAYBACK_ANCHOR_INEXACT;
				if (!aSoloud.mVoice[bus]->fork_busPassInfo(busHandle, chainRate[depth], chainResampler[depth]))
					return PLAYBACK_ANCHOR_NOT_FOUND;
				chain[depth] = (unsigned int)bus;
				depth++;
				busHandle = aSoloud.mVoice[bus]->mBusHandle;
			}

			// From the root down: each bus voice in its parent's pass gives
			// the pass of its children.
			while (depth > 0)
			{
				depth--;
				const AudioSourceInstance *busVoice = aSoloud.mVoice[chain[depth]];
				VoiceInPass b;
				const int state = voiceInPass(aList, busVoice, aPass, false, b);
				if (state != PLAYBACK_ANCHOR_OK && state != PLAYBACK_ANCHOR_DELAYED)
					return state;
				// A bounded loop on a bus would wrap its output mid-block.
				if (loopFrames(busVoice).bounded)
					return PLAYBACK_ANCHOR_INEXACT;
				// One bus frame per output, read on whole frames: then the
				// bus's frames sit on its parent's output grid. A bus that
				// once ran at another speed can keep a fractional phase.
				if (b.mStep != (unsigned int)FRAC_MUL || (b.mNextOffset % FRAC_MUL) != 0)
					return PLAYBACK_ANCHOR_INEXACT;
				aPass.mTime = b.mAnchorTime;
				aPass.mRate = b.mFrameRate;
				aPass.mSamplerate = chainRate[depth];
				aPass.mResampler = chainResampler[depth];
			}
			return PLAYBACK_ANCHOR_OK;
		}

		static const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();

		static void fillUnknown(double *aValues)
		{
			for (unsigned int k = 0; k < PLAYBACK_ANCHOR_VALUES; k++)
				aValues[k] = NOT_A_NUMBER;
		}

		// One handle's anchor; aValues gets PLAYBACK_ANCHOR_VALUES doubles.
		static int playbackAnchor(const Soloud &aSoloud, const ActiveListInfo &aList, handle aHandle, double *aValues)
		{
			fillUnknown(aValues);
			// 0 and group handles name no single voice
			// (getVoiceFromHandle_internal would pick a group's first one).
			if (aHandle == 0 || (aHandle & 0xfffff000) == 0xfffff000)
				return PLAYBACK_ANCHOR_NOT_FOUND;
			const int voiceIndex = aSoloud.getVoiceFromHandle_internal(aHandle);
			if (voiceIndex < 0)
				return PLAYBACK_ANCHOR_NOT_FOUND;
			if (aSoloud.isRenderAheadEnabled() && aSoloud.mRenderRing.isInited())
				return PLAYBACK_ANCHOR_RENDER_AHEAD;

			VoicePass pass;
			const int chainState = resolveVoicePass(aSoloud, aList, (unsigned int)voiceIndex, pass);
			if (chainState != PLAYBACK_ANCHOR_OK)
				return chainState;

			const AudioSourceInstance *voice = aSoloud.mVoice[voiceIndex];
			VoiceInPass v;
			const int state = voiceInPass(aList, voice, pass, true, v);
			if (state != PLAYBACK_ANCHOR_OK && state != PLAYBACK_ANCHOR_DELAYED && state != PLAYBACK_ANCHOR_PAUSED)
				return state;

			// The next unread frame, from the source's own cursor.
			const double base = voice->mBaseSamplerate;
			if (!(base > 0) || !std::isfinite(base))
				return PLAYBACK_ANCHOR_INEXACT;
			uint64_t cursor, length;
			if (!voice->fork_getSourceCursor(cursor, length) || cursor != voice->mSourceSamplePosition)
				return PLAYBACK_ANCHOR_INEXACT;
			const LoopFrames loop = loopFrames(voice);
			uint64_t loopEnd = 0;
			uint64_t nextFrame = cursor;
			if (loop.looping)
			{
				loopEnd = (loop.bounded && loop.end < length) ? loop.end : length;
				if (loop.start >= loopEnd)
					return PLAYBACK_ANCHOR_INEXACT;
				// Silence comes before the next unread frame, or is being
				// read: no source frame is heard then.
				if (loopGapAhead(voice, cursor >= loopEnd))
					return PLAYBACK_ANCHOR_INEXACT;
				// The next read wraps before it reads anything.
				if (cursor >= loopEnd || voice->mLoopGapFramesLeft == 0)
					nextFrame = loop.start;
			}
			else if (cursor >= length)
			{
				return PLAYBACK_ANCHOR_NOT_PLAYING;
			}

			double anchorFrame = (double)nextFrame;
			double anchorTime = v.mAnchorTime;
			if (state != PLAYBACK_ANCHOR_PAUSED && v.mTarget < 0)
			{
				// The next output already carries a frame after the next
				// unread one: anchor on that output instead.
				anchorFrame -= (double)v.mTarget / (double)FRAC_MUL;
				anchorTime = pass.mTime + (double)voice->mDelaySamples / pass.mRate;
				if (loop.looping)
				{
					if (anchorFrame >= (double)loopEnd)
					{
						// The next output is in the silence, or past it.
						if (loopGapFrames(voice) > 0)
						{
							fillUnknown(aValues);
							return PLAYBACK_ANCHOR_INEXACT;
						}
						const double start = (double)loop.start;
						anchorFrame = start + std::fmod(anchorFrame - start, (double)(loopEnd - loop.start));
					}
				}
				else if (anchorFrame >= (double)length)
				{
					// Only the zero padding after the end is left.
					fillUnknown(aValues);
					return PLAYBACK_ANCHOR_NOT_PLAYING;
				}
			}

			aValues[0] = anchorFrame;
			aValues[1] = (state == PLAYBACK_ANCHOR_PAUSED) ? NOT_A_NUMBER : anchorTime;
			aValues[2] = v.mFrameRate;
			aValues[3] = (double)v.mLag;
			aValues[4] = base;
			aValues[5] = loop.looping ? (double)loop.start : -1.0;
			aValues[6] = loop.looping ? (double)loopEnd : -1.0;
			aValues[7] = pass.mTime;
			aValues[8] = (double)voice->mBusHandle;
			return state;
		}
	}

	result Soloud::getPlaybackAnchors(const handle *aHandles, unsigned int aCount, time *aEngineTime, double *aValues, int *aStates)
	{
		if (aHandles == NULL || aEngineTime == NULL || aValues == NULL || aStates == NULL ||
			aCount == 0 || aCount > PLAYBACK_ANCHOR_MAX_HANDLES)
		{
			return INVALID_PARAMETER;
		}

		lockAudioMutex_internal();
		if (mSamplerate == 0)
		{
			unlockAudioMutex_internal();
			return UNKNOWN_ERROR;
		}
		const fork_playback::ActiveListInfo list = fork_playback::activeListInfo(*this);
		for (unsigned int i = 0; i < aCount; i++)
		{
			aStates[i] = fork_playback::playbackAnchor(
				*this, list, aHandles[i], aValues + (size_t)i * PLAYBACK_ANCHOR_VALUES);
		}
		*aEngineTime = mStreamTime;
		unlockAudioMutex_internal();
		return SO_NO_ERROR;
	}
}
