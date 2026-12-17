// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioToolkitTestUtils.h"
#include "Internationalization/Internationalization.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Utils/AudioToolkitWaveformUtils.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

#define AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS (EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

namespace UE::Audio::WidgetToolkit::Tests::AudioToolkitWaveformUtilsTestsPrivate
{
	// Interleaved stereo: channel 1 is silent, channel 2 a sine with the given period in frames.
	// The phase offset keeps samples off exact zero, so every crossing of 0 is unambiguous.
	TArray<float> MakeSilentAndSine(const int32 InNumFrames, const int32 InPeriodFrames)
	{
		TArray<float> Samples;
		Samples.Reserve(InNumFrames * 2);

		for (int32 Frame = 0; Frame < InNumFrames; ++Frame)
		{
			Samples.Add(0.0f);
			Samples.Add(static_cast<float>(FMath::Sin(UE_TWO_PI * static_cast<double>(Frame) / static_cast<double>(InPeriodFrames) + 0.3)));
		}

		return Samples;
	}

	float GetSample(const FAudioToolkitFixedSampledSequenceView& InView, int32 InChannelIndex, int32 InFrame)
	{
		return InView.SampleData[InFrame * static_cast<int32>(InView.NumDimensions) + InChannelIndex];
	}
}

// Display frames: the time window at the sample rate, rounded, and none without a rate or a window.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsDisplayFramesTest, "AudioWidgetToolkit.WaveformUtils.DisplayFrames", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsDisplayFramesTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestEqual(TEXT("10 ms at 48 kHz"), WaveformUtils::ComputeNumDisplayFrames(10.0f, 48000), 480);
	TestEqual(TEXT("1 ms at 44.1 kHz rounds"), WaveformUtils::ComputeNumDisplayFrames(1.0f, 44100), 44);
	TestEqual(TEXT("A window under one frame shows two"), WaveformUtils::ComputeNumDisplayFrames(0.01f, 48000), 2);
	TestEqual(TEXT("No sample rate"), WaveformUtils::ComputeNumDisplayFrames(10.0f, 0), 0);
	TestEqual(TEXT("No time window"), WaveformUtils::ComputeNumDisplayFrames(0.0f, 48000), 0);
	TestEqual(TEXT("A NaN time window"), WaveformUtils::ComputeNumDisplayFrames(std::numeric_limits<float>::quiet_NaN(), 48000), 0);
	TestEqual(TEXT("A huge time window clamps to the largest frame count"), WaveformUtils::ComputeNumDisplayFrames(1.0e9f, 48000), TNumericLimits<int32>::Max());

	return true;
}

// Channel: a 1-based channel number maps to a 0-based index, clamped to the channels the data has.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsChannelIndexTest, "AudioWidgetToolkit.WaveformUtils.ChannelIndex", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsChannelIndexTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestEqual(TEXT("Channel 1 is index 0"), WaveformUtils::GetChannelIndex(1, 2), 0);
	TestEqual(TEXT("Channel 2 is index 1"), WaveformUtils::GetChannelIndex(2, 2), 1);
	TestEqual(TEXT("A channel past the last clamps to the last"), WaveformUtils::GetChannelIndex(5, 2), 1);
	TestEqual(TEXT("Channel 0 clamps to the first"), WaveformUtils::GetChannelIndex(0, 2), 0);
	TestEqual(TEXT("The lowest channel number clamps to the first"), WaveformUtils::GetChannelIndex(TNumericLimits<int32>::Min(), 2), 0);
	TestEqual(TEXT("No channels"), WaveformUtils::GetChannelIndex(3, 0), 0);

	return true;
}

// Free running: without a trigger the newest frames are drawn; a short view sits against the right edge.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsFreeRunningTest, "AudioWidgetToolkit.WaveformUtils.FreeRunning", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsFreeRunningTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const TArray<float> LongSamples = Tests::MakeRamp(100);
	const FAudioToolkitWaveformSpan LongSpan = WaveformUtils::SelectSpan(Tests::MakeView(LongSamples, 1), 0, 40, EAudioToolkitWaveformTriggerMode::None, 0.0f);

	TestFalse(TEXT("Long view: not triggered"), LongSpan.bTriggered);
	TestEqual(TEXT("Long view: starts 40 frames from the end"), LongSpan.StartFrame, 60);
	TestEqual(TEXT("Long view: draws a full display"), LongSpan.NumFrames, 40);
	TestEqual(TEXT("Long view: no offset"), LongSpan.OffsetFrames, 0);

	const TArray<float> ShortSamples = Tests::MakeRamp(20);
	const FAudioToolkitWaveformSpan ShortSpan = WaveformUtils::SelectSpan(Tests::MakeView(ShortSamples, 1), 0, 40, EAudioToolkitWaveformTriggerMode::None, 0.0f);

	TestEqual(TEXT("Short view: starts at the first frame"), ShortSpan.StartFrame, 0);
	TestEqual(TEXT("Short view: draws every frame"), ShortSpan.NumFrames, 20);
	TestEqual(TEXT("Short view: offset to the right edge"), ShortSpan.OffsetFrames, 20);

	const FAudioToolkitWaveformSpan EmptySpan = WaveformUtils::SelectSpan(FAudioToolkitFixedSampledSequenceView(), 0, 40, EAudioToolkitWaveformTriggerMode::None, 0.0f);

	TestEqual(TEXT("Empty view: nothing to draw"), EmptySpan.NumFrames, 0);

	return true;
}

// Rising and falling triggers start at the latest crossing of the chosen channel that leaves a full display after it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsTriggerTest, "AudioWidgetToolkit.WaveformUtils.Trigger", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsTriggerTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;
	using namespace UE::Audio::WidgetToolkit::Tests::AudioToolkitWaveformUtilsTestsPrivate;

	constexpr int32 NumFrames = 96;
	constexpr int32 PeriodFrames = 16;
	constexpr int32 NumDisplayFrames = 32;
	constexpr int32 SineChannelIndex = 1;
	constexpr int32 LastQualifyingFrame = NumFrames - NumDisplayFrames;

	const TArray<float> Samples = MakeSilentAndSine(NumFrames, PeriodFrames);
	const FAudioToolkitFixedSampledSequenceView View = Tests::MakeView(Samples, 2);

	for (const EAudioToolkitWaveformTriggerMode Mode : { EAudioToolkitWaveformTriggerMode::Rising, EAudioToolkitWaveformTriggerMode::Falling })
	{
		const bool bRising = Mode == EAudioToolkitWaveformTriggerMode::Rising;
		const TCHAR* ModeName = bRising ? TEXT("Rising") : TEXT("Falling");

		const FAudioToolkitWaveformSpan Span = WaveformUtils::SelectSpan(View, SineChannelIndex, NumDisplayFrames, Mode, 0.0f);

		if (!TestTrue(FString::Printf(TEXT("%s: triggered"), ModeName), Span.bTriggered))
		{
			continue;
		}

		TestEqual(FString::Printf(TEXT("%s: draws a full display"), ModeName), Span.NumFrames, NumDisplayFrames);
		TestEqual(FString::Printf(TEXT("%s: no offset"), ModeName), Span.OffsetFrames, 0);

		if (!TestTrue(FString::Printf(TEXT("%s: leaves a full display after the crossing"), ModeName), Span.StartFrame >= 1 && Span.StartFrame <= LastQualifyingFrame))
		{
			continue;
		}

		const float Previous = GetSample(View, SineChannelIndex, Span.StartFrame - 1);
		const float Current = GetSample(View, SineChannelIndex, Span.StartFrame);
		TestTrue(FString::Printf(TEXT("%s: starts on a crossing in the right direction"), ModeName), bRising ? (Previous < 0.0f && Current >= 0.0f) : (Previous > 0.0f && Current <= 0.0f));

		// Any later qualifying crossing would be one period on, past the last frame that leaves a full display.
		TestTrue(FString::Printf(TEXT("%s: latest qualifying crossing"), ModeName), Span.StartFrame + PeriodFrames > LastQualifyingFrame);
	}

	const FAudioToolkitWaveformSpan SilentSpan = WaveformUtils::SelectSpan(View, 0, NumDisplayFrames, EAudioToolkitWaveformTriggerMode::Rising, 0.0f);

	TestFalse(TEXT("Silent channel: no crossing, so free running"), SilentSpan.bTriggered);
	TestEqual(TEXT("Silent channel: newest frames"), SilentSpan.StartFrame, NumFrames - NumDisplayFrames);

	const FAudioToolkitWaveformSpan HighThresholdSpan = WaveformUtils::SelectSpan(View, SineChannelIndex, NumDisplayFrames, EAudioToolkitWaveformTriggerMode::Rising, 1.5f);

	TestFalse(TEXT("Threshold above the signal: free running"), HighThresholdSpan.bTriggered);

	// With a display as long as the view, no crossing leaves a full display after it.
	const FAudioToolkitWaveformSpan NoRoomSpan = WaveformUtils::SelectSpan(View, SineChannelIndex, NumFrames, EAudioToolkitWaveformTriggerMode::Rising, 0.0f);

	TestFalse(TEXT("No room after a crossing: free running"), NoRoomSpan.bTriggered);

	return true;
}

// Vertical mapping: +1 at the top, -1 at the bottom, 0 in the middle, louder samples clamped.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsSampleToYTest, "AudioWidgetToolkit.WaveformUtils.SampleToY", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsSampleToYTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestEqual(TEXT("+1 at the top"), WaveformUtils::SampleToY(1.0f, 100.0f), 0.0f);
	TestEqual(TEXT("-1 at the bottom"), WaveformUtils::SampleToY(-1.0f, 100.0f), 100.0f);
	TestEqual(TEXT("0 in the middle"), WaveformUtils::SampleToY(0.0f, 100.0f), 50.0f);
	TestEqual(TEXT("+0.5 a quarter down"), WaveformUtils::SampleToY(0.5f, 100.0f), 25.0f);
	TestEqual(TEXT("Above +1 clamps to the top"), WaveformUtils::SampleToY(2.0f, 100.0f), 0.0f);
	TestEqual(TEXT("Below -1 clamps to the bottom"), WaveformUtils::SampleToY(-2.0f, 100.0f), 100.0f);

	return true;
}

// Line points: one point per frame across the display width while frames are few; a short view starts at its offset.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsLinePointsTest, "AudioWidgetToolkit.WaveformUtils.LinePoints", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsLinePointsTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Stereo, so the test also checks that only the chosen channel is read: channel 2 is the negated channel 1.
	const TArray<float> Samples = { 0.0f, -0.0f, 1.0f, -1.0f, 0.0f, -0.0f, -1.0f, 1.0f, 0.5f, -0.5f };
	const FAudioToolkitFixedSampledSequenceView View = Tests::MakeView(Samples, 2);
	const FVector2f Size(100.0f, 100.0f);

	TArray<FVector2f> Points;

	FAudioToolkitWaveformSpan FullSpan;
	FullSpan.NumFrames = 5;

	WaveformUtils::BuildPoints(View, 0, FullSpan, 5, Size, Points);

	if (TestEqual(TEXT("Full display: one point per frame"), Points.Num(), 5))
	{
		const float ExpectedX[] = { 0.0f, 20.0f, 40.0f, 60.0f, 80.0f };
		const float ExpectedY[] = { 50.0f, 0.0f, 50.0f, 100.0f, 25.0f };

		for (int32 Index = 0; Index < 5; ++Index)
		{
			TestEqual(FString::Printf(TEXT("Full display: point %d X"), Index), Points[Index].X, ExpectedX[Index], UE_KINDA_SMALL_NUMBER);
			TestEqual(FString::Printf(TEXT("Full display: point %d Y"), Index), Points[Index].Y, ExpectedY[Index], UE_KINDA_SMALL_NUMBER);
		}
	}

	WaveformUtils::BuildPoints(View, 1, FullSpan, 5, Size, Points);

	if (TestEqual(TEXT("Second channel: one point per frame"), Points.Num(), 5))
	{
		TestEqual(TEXT("Second channel: reads its own samples"), Points[1].Y, 100.0f, UE_KINDA_SMALL_NUMBER);
	}

	FAudioToolkitWaveformSpan ShortSpan;
	ShortSpan.StartFrame = 2;
	ShortSpan.NumFrames = 3;
	ShortSpan.OffsetFrames = 2;

	WaveformUtils::BuildPoints(View, 0, ShortSpan, 5, Size, Points);

	if (TestEqual(TEXT("Short view: one point per drawn frame"), Points.Num(), 3))
	{
		TestEqual(TEXT("Short view: starts at its offset"), Points[0].X, 40.0f, UE_KINDA_SMALL_NUMBER);
		TestEqual(TEXT("Short view: ends in the last slot"), Points[2].X, 80.0f, UE_KINDA_SMALL_NUMBER);
		TestEqual(TEXT("Short view: first point is frame 2"), Points[0].Y, 50.0f, UE_KINDA_SMALL_NUMBER);
	}

	FAudioToolkitWaveformSpan OutOfRangeSpan;
	OutOfRangeSpan.StartFrame = 3;
	OutOfRangeSpan.NumFrames = 5;

	WaveformUtils::BuildPoints(View, 0, OutOfRangeSpan, 5, Size, Points);

	TestEqual(TEXT("A span past the view draws nothing"), Points.Num(), 0);

	WaveformUtils::BuildPoints(View, 0, FullSpan, 5, FVector2f::ZeroVector, Points);

	TestEqual(TEXT("A zero-sized display draws nothing"), Points.Num(), 0);

	return true;
}

// Binned points: with many frames per pixel, each column draws the minimum and maximum of its frames.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsBinnedPointsTest, "AudioWidgetToolkit.WaveformUtils.BinnedPoints", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsBinnedPointsTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	constexpr int32 NumFrames = 1000;
	constexpr float Width = 100.0f;

	// A square wave of period 2 frames: every column holds both +0.5 and -0.5.
	TArray<float> Samples;
	Samples.Reserve(NumFrames);

	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		Samples.Add((Frame % 2) == 0 ? 0.5f : -0.5f);
	}

	const FAudioToolkitFixedSampledSequenceView View = Tests::MakeView(Samples, 1);

	FAudioToolkitWaveformSpan Span;
	Span.NumFrames = NumFrames;

	TArray<FVector2f> Points;
	WaveformUtils::BuildPoints(View, 0, Span, NumFrames, FVector2f(Width, 100.0f), Points);

	TestEqual(TEXT("Two points per column"), Points.Num(), 200);

	bool bAllInside = true;
	bool bAllAtExtremes = true;

	for (const FVector2f& Point : Points)
	{
		bAllInside &= Point.X >= 0.0f && Point.X <= Width;
		bAllAtExtremes &= FMath::IsNearlyEqual(Point.Y, 25.0f) || FMath::IsNearlyEqual(Point.Y, 75.0f);
	}

	bool bColumnsShareX = true;
	bool bColumnsSpanExtremes = true;

	for (int32 Index = 0; Index + 1 < Points.Num(); Index += 2)
	{
		bColumnsShareX &= Points[Index].X == Points[Index + 1].X;
		bColumnsSpanExtremes &= !FMath::IsNearlyEqual(Points[Index].Y, Points[Index + 1].Y);
	}

	TestTrue(TEXT("Every point is inside the display"), bAllInside);
	TestTrue(TEXT("Every point is a column's minimum or maximum"), bAllAtExtremes);
	TestTrue(TEXT("Each column shares one X"), bColumnsShareX);
	TestTrue(TEXT("Each column spans its minimum and maximum"), bColumnsSpanExtremes);

	// 48000 frames over 148 columns, a split whose last column edge falls short of the frame count in float.
	constexpr int32 NumLongFrames = 48000;

	TArray<float> LongSamples;
	LongSamples.SetNumZeroed(NumLongFrames);
	LongSamples.Last() = 1.0f;

	FAudioToolkitWaveformSpan LongSpan;
	LongSpan.NumFrames = NumLongFrames;

	WaveformUtils::BuildPoints(Tests::MakeView(LongSamples, 1), 0, LongSpan, NumLongFrames, FVector2f(148.0f, 100.0f), Points);

	const bool bLastPeakDrawn = Points.Num() >= 2 && (FMath::IsNearlyEqual(Points.Last().Y, 0.0f) || FMath::IsNearlyEqual(Points[Points.Num() - 2].Y, 0.0f));
	TestTrue(TEXT("A peak in the last frame is drawn in the last column"), bLastPeakDrawn);

	return true;
}

// Time axis: the window in the chosen unit, samples at the data's rate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsTimeAxisTest, "AudioWidgetToolkit.WaveformUtils.TimeAxis", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsTimeAxisTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestEqual(TEXT("Milliseconds"), WaveformUtils::GetTimeAxisEnd(10.0f, EAudioToolkitWaveformTimeUnit::Milliseconds, 48000), 10.0, UE_DOUBLE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Seconds"), WaveformUtils::GetTimeAxisEnd(250.0f, EAudioToolkitWaveformTimeUnit::Seconds, 48000), 0.25, UE_DOUBLE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Samples at 48 kHz"), WaveformUtils::GetTimeAxisEnd(1000.0f, EAudioToolkitWaveformTimeUnit::Samples, 48000), 48000.0, UE_DOUBLE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Samples at 44.1 kHz round"), WaveformUtils::GetTimeAxisEnd(1.0f, EAudioToolkitWaveformTimeUnit::Samples, 44100), 44.0, UE_DOUBLE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Samples without a rate"), WaveformUtils::GetTimeAxisEnd(10.0f, EAudioToolkitWaveformTimeUnit::Samples, 0), 0.0, UE_DOUBLE_KINDA_SMALL_NUMBER);

	return true;
}

// Decibel labels: the level of the distance from zero, at most one decimal, -inf for silence, both signs alike.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitWaveformUtilsDecibelLabelTest, "AudioWidgetToolkit.WaveformUtils.DecibelLabel", AUDIO_TOOLKIT_WAVEFORM_TEST_FLAGS)
bool FAudioToolkitWaveformUtilsDecibelLabelTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Labels format for the current culture; pin English for the comparison.
	FInternationalization::FCultureStateSnapshot OriginalCultureState;
	FInternationalization::Get().BackupCultureState(OriginalCultureState);
	FInternationalization::Get().SetCurrentCulture(TEXT("en"));

	TestEqual(TEXT("Full scale"), WaveformUtils::FormatAmplitudeDecibels(1.0), FString(TEXT("0")));
	TestEqual(TEXT("Half"), WaveformUtils::FormatAmplitudeDecibels(0.5), FString(TEXT("-6")));
	TestEqual(TEXT("Negative half"), WaveformUtils::FormatAmplitudeDecibels(-0.5), FString(TEXT("-6")));
	TestEqual(TEXT("A tenth"), WaveformUtils::FormatAmplitudeDecibels(0.1), FString(TEXT("-20")));
	TestEqual(TEXT("One decimal"), WaveformUtils::FormatAmplitudeDecibels(0.3), FString(TEXT("-10.5")));
	TestEqual(TEXT("Silence"), WaveformUtils::FormatAmplitudeDecibels(0.0), FString(TEXT("-inf")));

	FInternationalization::Get().RestoreCultureState(OriginalCultureState);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
