// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "PlayCheckRealtimeRecorder.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace PlayCheckRealtimeRecorderTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;
}
// Keyframes are forced on the first frame, then about once a second of wall clock at any frame rate.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckRealtimeKeyframeCadenceTest,
	"PlayCheck.RealtimeRecorder.KeyframeCadence", PlayCheckRealtimeRecorderTest::Flags)
bool FPlayCheckRealtimeKeyframeCadenceTest::RunTest(const FString& Parameters)
{
	constexpr int32 RecordFps = 30;
	constexpr double FrameInterval = 1.0 / RecordFps;
	constexpr double IntervalSeconds = FPlayCheckRealtimeRecorder::KeyframeIntervalSeconds;
	const auto KeyframeTimes = [](const TArray<double>& FrameTimes)
	{
		TArray<double> Keyframes;
		double PreviousKeyframeSeconds = 0.0;
		for (int32 FrameIndex = 0; FrameIndex < FrameTimes.Num(); ++FrameIndex)
		{
			if (FPlayCheckRealtimeRecorder::IsKeyframeDue(FrameIndex, FrameTimes[FrameIndex], PreviousKeyframeSeconds, FrameInterval))
			{
				PreviousKeyframeSeconds = FrameTimes[FrameIndex];
				Keyframes.Add(FrameTimes[FrameIndex]);
			}
		}
		return Keyframes;
	};
	const auto EvenTimes = [](const double StartSeconds, const double Step, const int32 Count)
	{
		TArray<double> Times;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Times.Add(StartSeconds + Index * Step);
		}
		return Times;
	};

	UTEST_TRUE("the first frame", FPlayCheckRealtimeRecorder::IsKeyframeDue(0, 12345.0, 12345.0, FrameInterval));

	struct FPace
	{
		double Fps;
		int32 FramesPerKeyframe;
	};
	for (const FPace Pace : { FPace{ 30.0, 30 }, FPace{ 10.0, 10 }, FPace{ 7.0, 7 } })
	{
		const TArray<double> Keyframes = KeyframeTimes(EvenTimes(100.0, 1.0 / Pace.Fps, 10 * Pace.FramesPerKeyframe));
		UTEST_EQUAL(*FString::Printf(TEXT("keyframes at %.0f fps"), Pace.Fps), Keyframes.Num(), 10);
		for (int32 Index = 1; Index < Keyframes.Num(); ++Index)
		{
			UTEST_EQUAL_TOLERANCE(*FString::Printf(TEXT("keyframe %d at %.0f fps, %d frames after the one before"), Index, Pace.Fps, Pace.FramesPerKeyframe),
				Keyframes[Index] - Keyframes[Index - 1], Pace.FramesPerKeyframe / Pace.Fps, 1.0e-6);
		}
	}
	{
		const TArray<double> Keyframes = KeyframeTimes(EvenTimes(100.0, 1.0 / 144.0, 1440));
		UTEST_TRUE("keyframes at 144 fps", Keyframes.Num() >= 9);
		for (int32 Index = 1; Index < Keyframes.Num(); ++Index)
		{
			const double Gap = Keyframes[Index] - Keyframes[Index - 1];
			UTEST_TRUE(*FString::Printf(TEXT("keyframe %d at 144 fps comes about a second after the one before (%.4f s)"), Index, Gap),
				Gap >= IntervalSeconds - 0.5 * FrameInterval - 1.0e-9 && Gap <= IntervalSeconds - 0.5 * FrameInterval + 1.0 / 144.0 + 1.0e-9);
		}
	}

	TArray<double> UnevenTimes;
	for (int32 Index = 0, StepMs = 15; Index < 400; ++Index, StepMs = 15 + (StepMs + 37) % 81)
	{
		UnevenTimes.Add((UnevenTimes.IsEmpty() ? 50.0 : UnevenTimes.Last()) + StepMs / 1000.0);
	}
	const TArray<double> Keyframes = KeyframeTimes(UnevenTimes);
	UTEST_TRUE("uneven frames have keyframes", Keyframes.Num() > 10);
	for (int32 Index = 1; Index < Keyframes.Num(); ++Index)
	{
		const double Gap = Keyframes[Index] - Keyframes[Index - 1];
		UTEST_TRUE(*FString::Printf(TEXT("uneven keyframe %d is about a second after the one before (%.3f s)"), Index, Gap),
			Gap >= IntervalSeconds - 0.5 * FrameInterval - 1.0e-9 && Gap <= IntervalSeconds + 0.095 + 1.0e-9);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
