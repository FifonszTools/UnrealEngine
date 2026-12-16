// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "WaveformLaneData.h"

#include "Math/NumericLimits.h"
#include "Math/Range.h"
#include "Math/UnrealMathUtility.h"
#include "SampledSequenceDrawingUtils.h"

namespace UE::SoundContainer::Editor
{
	namespace WaveformLaneDataPrivate
	{
		float ToLinearSample(int16 Sample)
		{
			return static_cast<float>(Sample) / static_cast<float>(TNumericLimits<int16>::Max());
		}

		// The mock's envelope outline: zero gain this fraction of the height above the bottom edge, and the ceiling gain
		// (about +6 dB, the top of its volume knob) this much of the height above that, which puts unity on the centre
		// line.
		constexpr float EnvelopeCeilingGain = 2.0f;
		constexpr float EnvelopeFloorFraction = 0.07f;
		constexpr float EnvelopeHeightFraction = 0.85f;
	}

	void GetWaveformLaneWindowBounds(const FWaveformLaneEnvelope& Envelope, float DurationSeconds, float& OutStartSeconds, float& OutEndSeconds)
	{
		OutStartSeconds = FMath::Clamp(Envelope.StartSeconds, 0.0f, DurationSeconds);
		OutEndSeconds = FMath::Clamp(Envelope.EndSeconds >= 0.0f ? Envelope.EndSeconds : DurationSeconds, OutStartSeconds, DurationSeconds);
	}

	TSharedRef<FWaveformLaneData> BuildWaveformLaneData(TConstArrayView<int16> InterleavedPcm, int32 NumChannels, uint32 SampleRate, int32 NumBins)
	{
		TSharedRef<FWaveformLaneData> Data = MakeShared<FWaveformLaneData>();
		Data->SampleRate = SampleRate;

		if (NumChannels <= 0 || NumBins <= 0 || InterleavedPcm.Num() < NumChannels)
		{
			return Data;
		}

		const int32 NumFrames = InterleavedPcm.Num() / NumChannels;
		Data->DurationSeconds = SampleRate > 0 ? static_cast<float>(NumFrames) / static_cast<float>(SampleRate) : 0.0f;

		const int32 ClampedNumBins = FMath::Min(NumBins, NumFrames);

		TArray<TRange<int16>> Bins;
		SampledSequenceDrawingUtils::GroupInterleavedSamplesIntoMinMaxBins(
			Bins, ClampedNumBins, InterleavedPcm.GetData(), InterleavedPcm.Num(), static_cast<uint16>(NumChannels));

		Data->Channels.SetNum(NumChannels);
		for (int32 Channel = 0; Channel < NumChannels; ++Channel)
		{
			Data->Channels[Channel].Maxs.SetNumUninitialized(ClampedNumBins);
			Data->Channels[Channel].Mins.SetNumUninitialized(ClampedNumBins);
		}

		for (int32 Bin = 0; Bin < ClampedNumBins; ++Bin)
		{
			for (int32 Channel = 0; Channel < NumChannels; ++Channel)
			{
				const TRange<int16>& BinRange = Bins[Bin * NumChannels + Channel];
				const float MinLinear = WaveformLaneDataPrivate::ToLinearSample(BinRange.GetLowerBoundValue());
				const float MaxLinear = WaveformLaneDataPrivate::ToLinearSample(BinRange.GetUpperBoundValue());

				FWaveformLanePeaks& Peaks = Data->Channels[Channel];
				Peaks.Mins[Bin] = MinLinear;
				Peaks.Maxs[Bin] = MaxLinear;

				if (FMath::Abs(MinLinear) >= FWaveformLaneData::ClipThreshold || FMath::Abs(MaxLinear) >= FWaveformLaneData::ClipThreshold)
				{
					Data->bHasClipping = true;
				}
			}
		}

		return Data;
	}

	bool IsWaveformBinClipped(float BinMax, float BinMin, float Gain)
	{
		if (FMath::Abs(BinMax) >= FWaveformLaneData::ClipThreshold || FMath::Abs(BinMin) >= FWaveformLaneData::ClipThreshold)
		{
			return true;
		}

		return FMath::Abs(BinMax * Gain) >= 1.0f || FMath::Abs(BinMin * Gain) >= 1.0f;
	}

	float FWaveformLaneEnvelope::EvaluateGain(float TimeSeconds, float DurationSeconds) const
	{
		// The window within the wave, as the outline and the generator see it, so a bound past the wave's end ramps
		// the bars where the sound actually ends.
		float WindowStartSeconds = 0.0f;
		float EffectiveEndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(*this, DurationSeconds, WindowStartSeconds, EffectiveEndSeconds);

		if (bPlaysBeforeStart && TimeSeconds < WindowStartSeconds)
		{
			return LevelLinear;
		}

		if (TimeSeconds < WindowStartSeconds || TimeSeconds > EffectiveEndSeconds)
		{
			return 0.0f;
		}

		float Gain = LevelLinear;

		if (FadeInSeconds > 0.0f)
		{
			const float FadeInEndSeconds = WindowStartSeconds + FadeInSeconds;
			if (TimeSeconds < FadeInEndSeconds)
			{
				Gain *= FMath::Clamp((TimeSeconds - WindowStartSeconds) / FadeInSeconds, 0.0f, 1.0f);
			}
		}

		if (FadeOutSeconds > 0.0f)
		{
			const float FadeOutStartSeconds = EffectiveEndSeconds - FadeOutSeconds;
			if (TimeSeconds > FadeOutStartSeconds)
			{
				Gain *= FMath::Clamp((EffectiveEndSeconds - TimeSeconds) / FadeOutSeconds, 0.0f, 1.0f);
			}
		}

		return Gain;
	}

	TArray<TArray<FVector2f>> BuildWaveformEnvelopeOutline(const FWaveformLaneEnvelope& Envelope, float DurationSeconds)
	{
		TArray<TArray<FVector2f>> Lines;
		if (DurationSeconds <= 0.0f)
		{
			return Lines;
		}

		float StartSeconds = 0.0f;
		float EndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(Envelope, DurationSeconds, StartSeconds, EndSeconds);
		const float FadeInSeconds = FMath::Max(0.0f, Envelope.FadeInSeconds);
		const float FadeOutSeconds = FMath::Max(0.0f, Envelope.FadeOutSeconds);

		// A fade longer than the window stops at the window's far end, at the gain it reaches there. A fade of no length
		// draws no line: the window's bar marks where the sound starts or stops, so the level runs to it without dropping
		// to the floor.
		const float FadeInEndSeconds = FMath::Min(StartSeconds + FadeInSeconds, EndSeconds);
		const float FadeOutStartSeconds = FMath::Max(EndSeconds - FadeOutSeconds, StartSeconds);
		if (FadeInSeconds > 0.0f)
		{
			const float FadeInEndGain = Envelope.LevelLinear * (FadeInEndSeconds - StartSeconds) / FadeInSeconds;
			Lines.Add({ FVector2f(StartSeconds, 0.0f), FVector2f(FadeInEndSeconds, FadeInEndGain) });
		}
		if (FadeInEndSeconds < FadeOutStartSeconds)
		{
			Lines.Add({ FVector2f(FadeInEndSeconds, Envelope.LevelLinear), FVector2f(FadeOutStartSeconds, Envelope.LevelLinear) });
		}
		if (FadeOutSeconds > 0.0f)
		{
			const float FadeOutStartGain = Envelope.LevelLinear * (EndSeconds - FadeOutStartSeconds) / FadeOutSeconds;
			Lines.Add({ FVector2f(FadeOutStartSeconds, FadeOutStartGain), FVector2f(EndSeconds, 0.0f) });
		}

		return Lines;
	}

	float GetWaveformLaneEnvelopeY(float LevelLinear)
	{
		using namespace WaveformLaneDataPrivate;

		return 1.0f - EnvelopeFloorFraction - FMath::Clamp(LevelLinear / EnvelopeCeilingGain, 0.0f, 1.0f) * EnvelopeHeightFraction;
	}

	float GetWaveformLaneEnvelopeLevel(float YFraction)
	{
		using namespace WaveformLaneDataPrivate;

		return FMath::Clamp((1.0f - EnvelopeFloorFraction - YFraction) / EnvelopeHeightFraction, 0.0f, 1.0f) * EnvelopeCeilingGain;
	}

	float DragWaveformLaneHandle(EWaveformLaneHandle Handle, const FWaveformLaneEnvelope& EnvelopeAtPress, float DurationSeconds, float DeltaSeconds, float DeltaYFraction)
	{
		float StartSeconds = 0.0f;
		float EndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(EnvelopeAtPress, DurationSeconds, StartSeconds, EndSeconds);

		// A stored fade longer than the window is drawn as long as the window, so a drag measures from that.
		const float WindowSeconds = EndSeconds - StartSeconds;

		float Value = 0.0f;
		switch (Handle)
		{
			case EWaveformLaneHandle::FadeIn:
				Value = FMath::Clamp(FMath::Min(EnvelopeAtPress.FadeInSeconds, WindowSeconds) + DeltaSeconds, 0.0f, WindowSeconds);
				break;

			case EWaveformLaneHandle::FadeOut:
				Value = FMath::Clamp(FMath::Min(EnvelopeAtPress.FadeOutSeconds, WindowSeconds) - DeltaSeconds, 0.0f, WindowSeconds);
				break;

			case EWaveformLaneHandle::Level:
			{
				// The drawn level follows the pointer within 0 and the ceiling, and the level scales with it, so one above the
				// ceiling, drawn pinned there, falls smoothly from where it is rather than jumping to the pointer.
				const float PressY = GetWaveformLaneEnvelopeY(EnvelopeAtPress.LevelLinear);
				const float DrawnAtPress = GetWaveformLaneEnvelopeLevel(PressY);
				const float Drawn = GetWaveformLaneEnvelopeLevel(PressY + DeltaYFraction);
				Value = DrawnAtPress > 0.0f ? EnvelopeAtPress.LevelLinear * (Drawn / DrawnAtPress) : Drawn;
				break;
			}

			case EWaveformLaneHandle::WindowStart:
				Value = FMath::Clamp(StartSeconds + DeltaSeconds, 0.0f, FMath::Max(0.0f, EndSeconds - WaveformLaneMinWindowSeconds));
				break;

			case EWaveformLaneHandle::WindowEnd:
				Value = FMath::Max(EndSeconds + DeltaSeconds, StartSeconds + WaveformLaneMinWindowSeconds);
				Value = Value >= DurationSeconds ? -1.0f : Value;
				break;
		}

		return Value;
	}

	TOptional<FVector2f> GetWaveformLaneBoxCenter(EWaveformLaneHandle Handle, const FWaveformLaneEnvelope& Envelope, float DurationSeconds, FVector2f WaveSize)
	{
		if (DurationSeconds <= 0.0f || Handle == EWaveformLaneHandle::WindowStart || Handle == EWaveformLaneHandle::WindowEnd
			|| (Handle == EWaveformLaneHandle::FadeOut && !Envelope.bHasFadeOut))
		{
			return { };
		}

		float StartSeconds = 0.0f;
		float EndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(Envelope, DurationSeconds, StartSeconds, EndSeconds);
		if (EndSeconds <= StartSeconds)
		{
			return { };
		}

		const float FadeInEndSeconds = FMath::Min(StartSeconds + FMath::Max(0.0f, Envelope.FadeInSeconds), EndSeconds);
		const float FadeOutStartSeconds = FMath::Max(EndSeconds - FMath::Max(0.0f, Envelope.FadeOutSeconds), StartSeconds);

		float Seconds = 0.5f * (FadeInEndSeconds + FadeOutStartSeconds);
		if (Handle == EWaveformLaneHandle::FadeIn)
		{
			Seconds = FadeInEndSeconds;
		}
		else if (Handle == EWaveformLaneHandle::FadeOut)
		{
			Seconds = FadeOutStartSeconds;
		}

		return FVector2f(Seconds / DurationSeconds * WaveSize.X, GetWaveformLaneEnvelopeY(Envelope.LevelLinear) * WaveSize.Y);
	}

	TOptional<EWaveformLaneHandle> FindWaveformLaneHandleAt(const FWaveformLaneEnvelope& Envelope, float DurationSeconds, FVector2f LocalPosition, FVector2f WaveSize, float ReachPixels)
	{
		if (DurationSeconds <= 0.0f || WaveSize.X <= 0.0f)
		{
			return { };
		}

		float StartSeconds = 0.0f;
		float EndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(Envelope, DurationSeconds, StartSeconds, EndSeconds);

		if (EndSeconds > StartSeconds)
		{
			TOptional<EWaveformLaneHandle> NearestBox;
			float NearestDistanceSquared = TNumericLimits<float>::Max();
			for (const EWaveformLaneHandle Box : { EWaveformLaneHandle::FadeIn, EWaveformLaneHandle::Level, EWaveformLaneHandle::FadeOut })
			{
				const TOptional<FVector2f> Center = GetWaveformLaneBoxCenter(Box, Envelope, DurationSeconds, WaveSize);
				if (!Center.IsSet())
				{
					continue;
				}

				const FVector2f Offset = LocalPosition - Center.GetValue();
				if (FMath::Abs(Offset.X) <= ReachPixels && FMath::Abs(Offset.Y) <= ReachPixels && Offset.SizeSquared() < NearestDistanceSquared)
				{
					NearestBox = Box;
					NearestDistanceSquared = Offset.SizeSquared();
				}
			}

			if (NearestBox.IsSet())
			{
				return NearestBox;
			}
		}

		const float PixelsPerSecond = WaveSize.X / DurationSeconds;
		const float StartX = StartSeconds * PixelsPerSecond;
		const float FromStartPixels = FMath::Abs(LocalPosition.X - StartX);
		const float FromEndPixels = FMath::Abs(LocalPosition.X - EndSeconds * PixelsPerSecond);
		if (FromStartPixels > ReachPixels && FromEndPixels > ReachPixels)
		{
			return { };
		}

		const bool bTakesStart = FromStartPixels < FromEndPixels || (FromStartPixels == FromEndPixels && LocalPosition.X <= StartX);
		return bTakesStart ? EWaveformLaneHandle::WindowStart : EWaveformLaneHandle::WindowEnd;
	}
} // namespace UE::SoundContainer::Editor
