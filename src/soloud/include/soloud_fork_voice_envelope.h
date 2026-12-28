// fork: The sample-accurate envelope of one voice: a clip gain, a fade in, a
// fade out and two ramps at the edges of a loop. The mixer multiplies the
// voice's output by it right after resampling and before pan and volume.
//
// Sample n = 0 is the first output sample the voice produced after its start,
// at the output rate. With d = n - start and L = length, both in frames:
//
//   fade in       d <= 0: 0    d >= L: 1    linear d / L
//                                           equal power sin(d / L * pi / 2)
//   fade out      d <= 0: 1    d >= L: 0    linear (L - d) / L
//                                           equal power cos(d / L * pi / 2)
//   boundary in   as a linear fade in with start 0
//   boundary out  as a linear fade out, off when its start is negative
//
//   gain(n) = clipGain * fadeIn(n) * fadeOut(n) * boundaryIn(n) * boundaryOut(n)
//
// There is no half-sample offset: d / L is what GPhil Studio's offline render
// uses (StudioEdgeFades). A part whose length is 0, or whose curve is
// VOICE_FADE_NONE, is off: its gain is 1 everywhere. The gain is computed in
// double and the product with the sample is rounded once.
#ifndef SOLOUD_FORK_VOICE_ENVELOPE_H
#define SOLOUD_FORK_VOICE_ENVELOPE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace SoLoud
{
	enum VoiceFadeCurve
	{
		VOICE_FADE_NONE = 0,
		VOICE_FADE_LINEAR = 1,
		VOICE_FADE_EQUAL_POWER = 2
	};

	struct VoiceEnvelope
	{
		float mClipGain = 1.0f;
		int64_t mFadeInStart = 0;
		int64_t mFadeInLength = 0;
		int mFadeInCurve = VOICE_FADE_NONE;
		int64_t mFadeOutStart = 0;
		int64_t mFadeOutLength = 0;
		int mFadeOutCurve = VOICE_FADE_NONE;
		int64_t mBoundaryInLength = 0;
		int64_t mBoundaryOutStart = -1;
		int64_t mBoundaryOutLength = 0;

		// False for a gain that is not finite or negative, a negative length
		// or an unknown curve. A start may be any number.
		bool isValid() const
		{
			// The bits, not the value: -ffast-math assumes there is no NaN.
			uint32_t bits;
			memcpy(&bits, &mClipGain, sizeof(bits));
			const bool gainOk = bits < 0x7f800000u || bits == 0x80000000u;
			return gainOk && mFadeInLength >= 0 && mFadeOutLength >= 0 &&
				mBoundaryInLength >= 0 && mBoundaryOutLength >= 0 &&
				mFadeInCurve >= VOICE_FADE_NONE && mFadeInCurve <= VOICE_FADE_EQUAL_POWER &&
				mFadeOutCurve >= VOICE_FADE_NONE && mFadeOutCurve <= VOICE_FADE_EQUAL_POWER;
		}

		// The gain of output sample aSample.
		double gainAt(int64_t aSample) const
		{
			return (double)mClipGain *
				ramp(aSample, mFadeInStart, mFadeInLength, mFadeInCurve, false) *
				ramp(aSample, mFadeOutStart, mFadeOutLength, mFadeOutCurve, true) *
				ramp(aSample, 0, mBoundaryInLength, VOICE_FADE_LINEAR, false) *
				ramp(aSample, mBoundaryOutStart, boundaryOutLength(), VOICE_FADE_LINEAR, true);
		}

		// Whether every sample from aFirst to aLast has the gain of aFirst.
		bool isConstant(int64_t aFirst, int64_t aLast) const
		{
			return isFlat(aFirst, aLast, mFadeInStart, mFadeInLength, mFadeInCurve) &&
				isFlat(aFirst, aLast, mFadeOutStart, mFadeOutLength, mFadeOutCurve) &&
				isFlat(aFirst, aLast, 0, mBoundaryInLength, VOICE_FADE_LINEAR) &&
				isFlat(aFirst, aLast, mBoundaryOutStart, boundaryOutLength(), VOICE_FADE_LINEAR);
		}

		// Multiply aFrames samples of each planar channel, aStride apart, by
		// the envelope. The first one is output sample aSample of the voice.
		void apply(float *aData, unsigned int aChannels, unsigned int aStride, unsigned int aFrames, int64_t aSample) const
		{
			if (aFrames == 0)
				return;
			unsigned int c, k;
			if (isConstant(aSample, aSample + (int64_t)(aFrames - 1)))
			{
				const double gain = gainAt(aSample);
				if (gain == 1.0)
					return;
				for (c = 0; c < aChannels; c++)
				{
					float *d = aData + c * aStride;
					for (k = 0; k < aFrames; k++)
						d[k] = (float)((double)d[k] * gain);
				}
				return;
			}
			for (k = 0; k < aFrames; k++)
			{
				const double gain = gainAt(aSample + (int64_t)k);
				for (c = 0; c < aChannels; c++)
					aData[c * aStride + k] = (float)((double)aData[c * aStride + k] * gain);
			}
		}

	private:
		int64_t boundaryOutLength() const
		{
			return mBoundaryOutStart < 0 ? 0 : mBoundaryOutLength;
		}

		// Frames from aStart to aSample, which is not before it. Unsigned:
		// the difference of two int64_t may not fit in one.
		static uint64_t framesSince(int64_t aSample, int64_t aStart)
		{
			return (uint64_t)aSample - (uint64_t)aStart;
		}

		static double ramp(int64_t aSample, int64_t aStart, int64_t aLength, int aCurve, bool aOut)
		{
			if (aLength <= 0 || aCurve == VOICE_FADE_NONE)
				return 1.0;
			if (aSample <= aStart)
				return aOut ? 1.0 : 0.0;
			const uint64_t d = framesSince(aSample, aStart);
			const uint64_t length = (uint64_t)aLength;
			if (d >= length)
				return aOut ? 0.0 : 1.0;
			if (aCurve == VOICE_FADE_EQUAL_POWER)
			{
				const double angle = (double)d / (double)length * 1.57079632679489661923;
				return aOut ? cos(angle) : sin(angle);
			}
			return (double)(aOut ? length - d : d) / (double)length;
		}

		static bool isFlat(int64_t aFirst, int64_t aLast, int64_t aStart, int64_t aLength, int aCurve)
		{
			return aLength <= 0 || aCurve == VOICE_FADE_NONE || aLast <= aStart ||
				(aFirst > aStart && framesSince(aFirst, aStart) >= (uint64_t)aLength);
		}
	};
}

#endif
