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
// helpers shared by the mixer (soloud.cpp), the loop reader
// (soloud_core_looping.cpp), Soloud::seek (soloud_core_basicops.cpp), the
// voice-group start (soloud_core_voicegroup_start.cpp) and the playback
// anchor getter (soloud_core_playback_anchor.cpp). They exist so those places
// compute loop frames, mixer steps and the read cursor the same way, bit for
// bit.

#ifndef SOLOUD_FORK_PLAYBACK_H
#define SOLOUD_FORK_PLAYBACK_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "soloud.h"

namespace SoLoud
{
	namespace fork_playback
	{
		// Same values as FIXPOINT_FRAC_BITS / FIXPOINT_FRAC_MUL in soloud.cpp,
		// which checks them with a static_assert.
		static const int FRAC_BITS = 20;
		static const int FRAC_MUL = 1 << FRAC_BITS;

		// Source frame at aPosition seconds: floor for a loop start, ceil for
		// a loop end, with a 1e-6 frame guard against float noise.
		static inline uint64_t sourceFrameAt(time aPosition, float aSamplerate, bool aRoundUp)
		{
			if (aPosition <= 0 || aSamplerate <= 0)
				return 0;
			double frame = aPosition * aSamplerate;
			return (uint64_t)(aRoundUp ? ceil(frame - 1e-6) : floor(frame + 1e-6));
		}

		struct LoopFrames
		{
			bool looping;
			// A loop with an end before the natural source end.
			bool bounded;
			uint64_t start;
			uint64_t end;
		};

		// The loop region as the reader uses it.
		static inline LoopFrames loopFrames(const AudioSourceInstance *aVoice)
		{
			LoopFrames r;
			r.looping = (aVoice->mFlags & AudioSourceInstance::LOOPING) != 0;
			r.start = (aVoice->mLoopStartFrame >= 0)
				? (uint64_t)aVoice->mLoopStartFrame
				: sourceFrameAt(aVoice->mLoopPoint, aVoice->mBaseSamplerate, false);
			r.end = (aVoice->mLoopEndFrame >= 0)
				? (uint64_t)aVoice->mLoopEndFrame
				: sourceFrameAt(aVoice->mLoopEndPoint, aVoice->mBaseSamplerate, true);
			r.bounded = r.looping &&
				(aVoice->mLoopEndFrame >= 0 ? aVoice->mLoopEndFrame > 0 : aVoice->mLoopEndPoint > 0) &&
				r.end > r.start;
			return r;
		}

		// Fixed-point source step of a voice at aVoiceRate mixed by a pass at
		// aPassRate: exactly the mixer's audible-branch expression.
		static inline unsigned int stepFixed(float aVoiceRate, float aPassRate)
		{
			float step = aVoiceRate / aPassRate;
			// avoid step overflow; written so a NaN step is caught too.
			if (!(step <= (1 << (32 - FRAC_BITS))))
				step = 0;
			return (int)floor(step * FRAC_MUL);
		}

		// Seek time for a loop wrap. A source that reports its read cursor
		// seeks to the loop start frame itself, so it lands on that exact frame
		// (WavInstance rounds the seek time to the nearest frame). Every other
		// source keeps the original seek time.
		static inline double wrapSeekTime(const AudioSourceInstance *aVoice, uint64_t aLoopStartFrame)
		{
			uint64_t frame, length;
			if (aVoice->mBaseSamplerate > 0 && aVoice->fork_getSourceCursor(frame, length))
				return (double)aLoopStartFrame / aVoice->mBaseSamplerate;
			return (aVoice->mLoopStartFrame >= 0 && aVoice->mBaseSamplerate > 0)
				? ((double)aVoice->mLoopStartFrame / aVoice->mBaseSamplerate)
				: aVoice->mLoopPoint;
		}

		// After a seek: the frame counter follows the source's real cursor
		// when it reports one, else aFallback (the original value).
		static inline void syncSourceCursor(AudioSourceInstance *aVoice, uint64_t aFallback)
		{
			uint64_t frame, length;
			aVoice->mSourceSamplePosition =
				aVoice->fork_getSourceCursor(frame, length) ? frame : aFallback;
		}

		// Longest loop gap, in seconds.
		static const double MAX_LOOP_GAP = 5.0;

		// Source frames of a gap that starts now. A voice consumes mSamplerate
		// frames per second, its play speed included, so the gap lasts its real
		// time at any speed.
		static inline long long loopGapFrames(const AudioSourceInstance *aVoice)
		{
			const double frames = aVoice->mLoopGap * (double)aVoice->mSamplerate;
			// Written so a NaN is caught too.
			if (!(frames >= 0.5) || !(frames < 9e15))
				return 0;
			return (long long)floor(frames + 0.5);
		}

		// Whether a gap runs or the next read starts one, given that the read
		// cursor is at the loop end or not.
		static inline bool loopGapAhead(const AudioSourceInstance *aVoice, bool aAtLoopEnd)
		{
			if (aVoice->mLoopGapFramesLeft >= 0)
				return aVoice->mLoopGapFramesLeft > 0;
			return aAtLoopEnd && loopGapFrames(aVoice) > 0;
		}

		// At the loop end: starts the gap. False when there is none.
		static inline bool startLoopGap(AudioSourceInstance *aVoice)
		{
			if (!(aVoice->mLoopGap > 0))
				return false;
			const long long frames = loopGapFrames(aVoice);
			if (frames <= 0)
				return false;
			aVoice->mLoopGapFramesLeft = frames;
			aVoice->mLoopGapFramesRead = 0;
			return true;
		}

		static inline void endLoopGap(AudioSourceInstance *aVoice)
		{
			aVoice->mLoopGapFramesLeft = -1;
			aVoice->mLoopGapFramesRead = 0;
		}

		// Drops a running gap of a voice that stops looping and goes on past
		// the loop end: the position, which ran on through the silence, goes
		// back by it, so it names the frame that is heard again.
		static inline void cancelLoopGap(AudioSourceInstance *aVoice)
		{
			if (aVoice->mLoopGapFramesLeft >= 0 && aVoice->mBaseSamplerate > 0)
			{
				aVoice->mStreamPosition -= (double)aVoice->mLoopGapFramesRead / aVoice->mBaseSamplerate;
				if (aVoice->mStreamPosition < 0)
					aVoice->mStreamPosition = 0;
			}
			endLoopGap(aVoice);
		}

		// Reads the running gap: zeroes up to aFrames frames of every channel
		// from aOffset of a planar buffer and returns how many.
		static inline unsigned int readLoopGap(AudioSourceInstance *aVoice, float *aBuffer, unsigned int aOffset, unsigned int aFrames, unsigned int aBufferSize)
		{
			if (aVoice->mLoopGapFramesLeft < (long long)aFrames)
				aFrames = (unsigned int)aVoice->mLoopGapFramesLeft;
			for (unsigned int c = 0; c < aVoice->mChannels; c++)
				memset(aBuffer + (size_t)c * aBufferSize + aOffset, 0, aFrames * sizeof(float));
			aVoice->mLoopGapFramesLeft -= aFrames;
			aVoice->mLoopGapFramesRead += aFrames;
			return aFrames;
		}

		// What the next mix will do with the active-voice list, read once per
		// call under the audio mutex (soloud_core_playback_anchor.cpp).
		struct ActiveListInfo
		{
			// The list will be used as it is.
			bool clean;
			// The list is dirty and every candidate fits in it, so every
			// candidate will be active.
			bool candidatesFit;
		};
		ActiveListInfo activeListInfo(const Soloud &aSoloud);

		// The mix pass a voice is mixed in: the root mix or a bus block.
		struct VoicePass
		{
			// Engine time of the pass's next output.
			double mTime;
			// Pass outputs per engine second.
			double mRate;
			// The sample rate the pass computes its children's steps with.
			float mSamplerate;
			unsigned int mResampler;
		};

		// The pass that mixes aVoice, under the audio mutex. Returns
		// PLAYBACK_ANCHOR_OK when the pass is the root mix or an exact
		// unit-step bus chain; otherwise the PlaybackAnchorState that rules
		// the chain out.
		int resolveVoicePass(const Soloud &aSoloud, const ActiveListInfo &aList, unsigned int aVoice, VoicePass &aPass);
	}
}

#endif
