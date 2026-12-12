/*
Copyright (c) 2023-2026 the flutter_soloud authors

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

#include "soloud.h"
#include "soloud_fork_playback.h" // fork: shared with the playback anchors

namespace SoLoud
{
	unsigned int Soloud::readSourceSamples_internal(AudioSourceInstance *aVoice,
		float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize)
	{
		unsigned int readCount = 0;
		bool restartedWithoutProgress = false;

		while (readCount < aSamplesToRead)
		{
			// fork: one loop-frame rule for the reader and the playback anchors.
			const fork_playback::LoopFrames loop = fork_playback::loopFrames(aVoice);
			const bool looping = loop.looping;
			const uint64_t loopStartFrame = loop.start;
			const uint64_t loopEndFrame = loop.end;
			const bool boundedLoop = loop.bounded;

			// fork: the silence between two loops. Once started it runs to its
			// end, whatever the loop region becomes, and then wraps.
			if (aVoice->mLoopGapFramesLeft >= 0)
			{
				if (!looping)
				{
					fork_playback::cancelLoopGap(aVoice);
					continue;
				}
				if (aVoice->mLoopGapFramesLeft > 0)
				{
					readCount += fork_playback::readLoopGap(aVoice, aBuffer,
						readCount, aSamplesToRead - readCount, aBufferSize);
					continue;
				}
				if (aVoice->seek(fork_playback::wrapSeekTime(aVoice, loopStartFrame),
					mScratch.mData, mScratchSize) != SO_NO_ERROR)
				{
					break;
				}
				fork_playback::syncSourceCursor(aVoice, loopStartFrame);
				fork_playback::endLoopGap(aVoice);
				if (boundedLoop && aVoice->mSourceSamplePosition >= loopEndFrame)
				{
					break;
				}
				aVoice->mLoopCount++;
				restartedWithoutProgress = true;
				continue;
			}

			if (boundedLoop && aVoice->mSourceSamplePosition >= loopEndFrame)
			{
				if (fork_playback::startLoopGap(aVoice)) // fork: silence first
					continue;
				const double seekTime = fork_playback::wrapSeekTime(aVoice, loopStartFrame); // fork: exact frame
				if (aVoice->seek(seekTime, mScratch.mData,
					mScratchSize) != SO_NO_ERROR)
				{
					break;
				}
				fork_playback::syncSourceCursor(aVoice, loopStartFrame); // fork: real cursor
				if (aVoice->mSourceSamplePosition >= loopEndFrame)
				{
					break;
				}
				aVoice->mLoopCount++;
				restartedWithoutProgress = true;
				continue;
			}

			if (aVoice->hasEnded() && !looping)
				break;

			unsigned int requested = aSamplesToRead - readCount;
			if (boundedLoop)
			{
				const uint64_t framesToEnd =
					loopEndFrame - aVoice->mSourceSamplePosition;
				if (framesToEnd < requested)
					requested = (unsigned int)framesToEnd;
			}

			unsigned int decoded = aVoice->getAudio(
				aBuffer + readCount, requested, aBufferSize);
			if (decoded > requested)
				decoded = requested;
			aVoice->mSourceSamplePosition += decoded;
			readCount += decoded;

			if (decoded == requested)
			{
				restartedWithoutProgress = false;
				continue;
			}

			if (!looping || (decoded == 0 && restartedWithoutProgress))
				break;
			if (fork_playback::startLoopGap(aVoice)) // fork: silence first
				continue;

			const double seekTime = fork_playback::wrapSeekTime(aVoice, loopStartFrame); // fork: exact frame
			if (aVoice->seek(seekTime, mScratch.mData,
				mScratchSize) != SO_NO_ERROR)
			{
				break;
			}
			fork_playback::syncSourceCursor(aVoice, loopStartFrame); // fork: real cursor
			aVoice->mLoopCount++;
			restartedWithoutProgress = decoded == 0;
		}

		return readCount;
	}
}
