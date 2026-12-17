// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Utils/AudioToolkitWaveformUtils.h"

#include "DSP/Dsp.h"
#include "Internationalization/Text.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"

namespace UE::Audio::WidgetToolkit::WaveformUtils
{
	namespace AudioToolkitWaveformUtilsPrivate
	{
		float GetSample(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, int32 InFrame)
		{
			return InView.SampleData[InFrame * static_cast<int32>(InView.NumDimensions) + InChannelIndex];
		}

		bool IsCrossing(float InPrevious, float InCurrent, EAudioToolkitWaveformTriggerMode InMode, float InThreshold)
		{
			switch (InMode)
			{
			case EAudioToolkitWaveformTriggerMode::Rising:
				return InPrevious < InThreshold && InCurrent >= InThreshold;

			case EAudioToolkitWaveformTriggerMode::Falling:
				return InPrevious > InThreshold && InCurrent <= InThreshold;

			default:
				return false;
			}
		}
	}

	int32 ComputeNumDisplayFrames(float InTimeWindowMs, uint32 InSampleRate)
	{
		if (!FMath::IsFinite(InTimeWindowMs) || InTimeWindowMs <= 0.0f || InSampleRate == 0)
		{
			return 0;
		}

		// Clamped before rounding, so a huge window cannot overflow the frame count.
		const double NumFrames = FMath::Min(static_cast<double>(InTimeWindowMs) * 0.001 * static_cast<double>(InSampleRate), static_cast<double>(TNumericLimits<int32>::Max()));

		// At least two frames, so the display always has a line to draw.
		return FMath::Max(static_cast<int32>(FMath::RoundToDouble(NumFrames)), 2);
	}

	int32 GetChannelIndex(int32 InChannel, uint32 InNumChannels)
	{
		if (InNumChannels == 0)
		{
			return 0;
		}

		return FMath::Clamp(InChannel, 1, static_cast<int32>(InNumChannels)) - 1;
	}

	int32 FindLatestTriggerFrame(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, EAudioToolkitWaveformTriggerMode InMode, float InThreshold, int32 InLastFrame)
	{
		using namespace AudioToolkitWaveformUtilsPrivate;

		if (InMode == EAudioToolkitWaveformTriggerMode::None || InView.NumDimensions == 0 || InChannelIndex < 0 || InChannelIndex >= static_cast<int32>(InView.NumDimensions))
		{
			return INDEX_NONE;
		}

		const int32 NumFrames = InView.SampleData.Num() / static_cast<int32>(InView.NumDimensions);
		const int32 LastFrame = FMath::Min(InLastFrame, NumFrames - 1);

		for (int32 Frame = LastFrame; Frame >= 1; --Frame)
		{
			if (IsCrossing(GetSample(InView, InChannelIndex, Frame - 1), GetSample(InView, InChannelIndex, Frame), InMode, InThreshold))
			{
				return Frame;
			}
		}

		return INDEX_NONE;
	}

	FAudioToolkitWaveformSpan SelectSpan(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, int32 InNumDisplayFrames, EAudioToolkitWaveformTriggerMode InMode, float InThreshold)
	{
		FAudioToolkitWaveformSpan Span;

		if (InView.NumDimensions == 0 || InNumDisplayFrames <= 0)
		{
			return Span;
		}

		const int32 NumFrames = InView.SampleData.Num() / static_cast<int32>(InView.NumDimensions);

		// A crossing qualifies only with a full display of frames from it, so a triggered trace never stops short.
		const int32 TriggerFrame = FindLatestTriggerFrame(InView, InChannelIndex, InMode, InThreshold, NumFrames - InNumDisplayFrames);

		if (TriggerFrame != INDEX_NONE)
		{
			Span.StartFrame = TriggerFrame;
			Span.NumFrames = InNumDisplayFrames;
			Span.bTriggered = true;

			return Span;
		}

		Span.NumFrames = FMath::Min(NumFrames, InNumDisplayFrames);
		Span.StartFrame = NumFrames - Span.NumFrames;
		Span.OffsetFrames = InNumDisplayFrames - Span.NumFrames;

		return Span;
	}

	float SampleToY(float InSample, float InHeight)
	{
		const float HalfHeight = InHeight * 0.5f;

		return HalfHeight - FMath::Clamp(InSample, -1.0f, 1.0f) * HalfHeight;
	}

	void BuildPoints(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, const FAudioToolkitWaveformSpan& InSpan, int32 InNumDisplayFrames, const FVector2f& InSize, TArray<FVector2f>& OutPoints)
	{
		using namespace AudioToolkitWaveformUtilsPrivate;

		OutPoints.Reset();

		const int32 NumViewFrames = InView.NumDimensions > 0 ? InView.SampleData.Num() / static_cast<int32>(InView.NumDimensions) : 0;

		if (InSpan.NumFrames <= 0 || InNumDisplayFrames <= 0 || InChannelIndex < 0 || InChannelIndex >= static_cast<int32>(InView.NumDimensions) || InSpan.StartFrame < 0 || InSpan.StartFrame + InSpan.NumFrames > NumViewFrames)
		{
			return;
		}

		const float Width = InSize.X;
		const float Height = InSize.Y;

		if (Width <= 0.0f || Height <= 0.0f)
		{
			return;
		}

		// Display slot S starts at S * SlotWidth, the time S / SampleRate on a time axis that spans the display.
		const float SlotWidth = Width / static_cast<float>(InNumDisplayFrames);
		const int32 NumColumns = FMath::Max(FMath::CeilToInt(Width), 1);

		if (InSpan.NumFrames <= NumColumns * 2)
		{
			OutPoints.Reserve(InSpan.NumFrames);

			for (int32 Index = 0; Index < InSpan.NumFrames; ++Index)
			{
				const float X = static_cast<float>(InSpan.OffsetFrames + Index) * SlotWidth;
				const float Y = SampleToY(GetSample(InView, InChannelIndex, InSpan.StartFrame + Index), Height);

				OutPoints.Emplace(X, Y);
			}

			return;
		}

		OutPoints.Reserve(NumColumns * 2);

		const int32 FirstSlot = InSpan.OffsetFrames;
		const int32 EndSlot = InSpan.OffsetFrames + InSpan.NumFrames;
		// The first slot whose position is at or past a column's left edge, in whole numbers so the last column ends at the last slot.
		const auto GetColumnStartSlot = [InNumDisplayFrames, NumColumns](const int32 InColumn)
		{
			return static_cast<int32>((static_cast<int64>(InColumn) * InNumDisplayFrames + NumColumns - 1) / NumColumns);
		};

		for (int32 Column = 0; Column < NumColumns; ++Column)
		{
			const int32 ColumnFirstSlot = FMath::Max(GetColumnStartSlot(Column), FirstSlot);
			const int32 ColumnEndSlot = FMath::Min(GetColumnStartSlot(Column + 1), EndSlot);

			if (ColumnFirstSlot >= ColumnEndSlot)
			{
				continue;
			}

			float MinSample = TNumericLimits<float>::Max();
			float MaxSample = TNumericLimits<float>::Lowest();

			for (int32 Slot = ColumnFirstSlot; Slot < ColumnEndSlot; ++Slot)
			{
				const float Sample = GetSample(InView, InChannelIndex, InSpan.StartFrame + Slot - InSpan.OffsetFrames);

				MinSample = FMath::Min(MinSample, Sample);
				MaxSample = FMath::Max(MaxSample, Sample);
			}

			// Alternating the order keeps the joining segments short between neighbouring columns.
			const float X = FMath::Min((static_cast<float>(Column) + 0.5f) * Width / static_cast<float>(NumColumns), Width);
			const bool bMaxFirst = (Column % 2) == 0;

			OutPoints.Emplace(X, SampleToY(bMaxFirst ? MaxSample : MinSample, Height));
			OutPoints.Emplace(X, SampleToY(bMaxFirst ? MinSample : MaxSample, Height));
		}
	}

	double GetTimeAxisEnd(float InTimeWindowMs, EAudioToolkitWaveformTimeUnit InUnit, uint32 InSampleRate)
	{
		const double TimeWindowMs = FMath::Max(static_cast<double>(InTimeWindowMs), 0.0);

		switch (InUnit)
		{
		case EAudioToolkitWaveformTimeUnit::Seconds:
			return TimeWindowMs * 0.001;

		case EAudioToolkitWaveformTimeUnit::Samples:
			return FMath::RoundToDouble(TimeWindowMs * 0.001 * static_cast<double>(InSampleRate));

		default:
			return TimeWindowMs;
		}
	}

	FString FormatAmplitudeDecibels(double InValue)
	{
		// -160 dB, the floor ConvertToDecibels clamps to; anything quieter reads as -inf.
		constexpr double MinAmplitude = 1.0e-8;

		const double Amplitude = FMath::Abs(InValue);

		if (Amplitude <= MinAmplitude)
		{
			return TEXT("-inf");
		}

		const double Decibels = ::Audio::ConvertToDecibels(static_cast<float>(Amplitude));

		FNumberFormattingOptions Options;
		Options.SetUseGrouping(false);
		Options.SetMaximumFractionalDigits(1);

		// Values that round to zero print unsigned, so a level just under 0 dB never reads "-0".
		const double DisplayDecibels = FMath::Abs(Decibels) < 0.05 ? 0.0 : Decibels;

		return FText::AsNumber(DisplayDecibels, &Options).ToString();
	}
}
