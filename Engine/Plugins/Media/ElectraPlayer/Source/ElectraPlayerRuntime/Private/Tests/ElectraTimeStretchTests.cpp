// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Utilities/WSOLATimeStretcher.h"

namespace ElectraTimeStretchTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Everything a stretcher produced for one stream: interleaved samples and the input frame map. */
	struct FStretchOutput
	{
		TArray<float> Samples;
		TArray<double> FrameMap;
		int32 NumChannels = 0;
		int32 NumFrames() const { return NumChannels > 0 ? Samples.Num() / NumChannels : 0; }
	};

	/** Copies all available output (samples and map) and consumes it. */
	void DrainAvailable(FWSOLATimeStretcher& InStretcher, FStretchOutput& OutOutput)
	{
		const int32 NumAvail = InStretcher.GetNumAvailableFrames();
		if (NumAvail > 0)
		{
			const float* Samples = InStretcher.GetProcessedSamples();
			const double* Map = InStretcher.GetInputFrameMap();
			if (Samples)
			{
				OutOutput.Samples.Append(Samples, NumAvail * InStretcher.GetNumChannels());
			}
			if (Map)
			{
				OutOutput.FrameMap.Append(Map, NumAvail);
			}
			InStretcher.ConsumeFrames(NumAvail);
		}
	}

	/** Pushes interleaved input in chunks of InChunkFrames, collecting output after each push, then flushes. */
	FStretchOutput RunStream(FWSOLATimeStretcher& InStretcher, const TArray<float>& InInterleaved, int32 InChunkFrames, bool bInFlush = true)
	{
		FStretchOutput Out;
		Out.NumChannels = InStretcher.GetNumChannels();
		const int32 TotalFrames = InInterleaved.Num() / Out.NumChannels;
		for(int32 Frame = 0; Frame < TotalFrames; Frame += InChunkFrames)
		{
			const int32 Num = FMath::Min(InChunkFrames, TotalFrames - Frame);
			InStretcher.PushFrames(InInterleaved.GetData() + Frame * Out.NumChannels, Num);
			DrainAvailable(InStretcher, Out);
		}
		if (bInFlush)
		{
			InStretcher.Flush();
			DrainAvailable(InStretcher, Out);
		}
		return Out;
	}

	/** Interleaved sine of the given frequency, the same in every channel. */
	TArray<float> MakeSine(int32 InSampleRate, int32 InNumChannels, int32 InNumFrames, double InFrequency, float InAmplitude = 0.5f)
	{
		TArray<float> Out;
		Out.SetNumUninitialized(InNumFrames * InNumChannels);
		for(int32 i = 0; i < InNumFrames; ++i)
		{
			const float V = InAmplitude * (float)FMath::Sin(2.0 * UE_DOUBLE_PI * InFrequency * (double)i / (double)InSampleRate);
			for(int32 c = 0; c < InNumChannels; ++c)
			{
				Out[i * InNumChannels + c] = V;
			}
		}
		return Out;
	}

	/** Interleaved deterministic white noise, independent per channel. */
	TArray<float> MakeNoise(int32 InNumChannels, int32 InNumFrames, int32 InSeed)
	{
		FRandomStream Rand(InSeed);
		TArray<float> Out;
		Out.SetNumUninitialized(InNumFrames * InNumChannels);
		for(int32 i = 0; i < Out.Num(); ++i)
		{
			Out[i] = Rand.FRandRange(-0.5f, 0.5f);
		}
		return Out;
	}

	/** Counts rising zero crossings of channel InChannel between frames InFrom and InTo. */
	int32 CountRisingZeroCrossings(const FStretchOutput& InOutput, int32 InChannel, int32 InFrom, int32 InTo)
	{
		int32 Count = 0;
		for(int32 i = FMath::Max(1, InFrom); i < InTo; ++i)
		{
			const float Prev = InOutput.Samples[(i - 1) * InOutput.NumChannels + InChannel];
			const float Cur = InOutput.Samples[i * InOutput.NumChannels + InChannel];
			if (Prev < 0.0f && Cur >= 0.0f)
			{
				++Count;
			}
		}
		return Count;
	}

	/** Largest absolute difference between two outputs over their common length. */
	float MaxAbsDifference(const FStretchOutput& A, const FStretchOutput& B)
	{
		float MaxDiff = 0.0f;
		const int32 Num = FMath::Min(A.Samples.Num(), B.Samples.Num());
		for(int32 i = 0; i < Num; ++i)
		{
			MaxDiff = FMath::Max(MaxDiff, FMath::Abs(A.Samples[i] - B.Samples[i]));
		}
		return MaxDiff;
	}

	/** Runs one second of a sine through the stretcher and checks output length and pitch. */
	void CheckLengthAndPitch(FAutomationTestBase& InTest, int32 InSampleRate, int32 InNumChannels, float InRatio)
	{
		const int32 NumFrames = InSampleRate;
		const double Frequency = 440.0;
		FWSOLATimeStretcher Stretcher;
		Stretcher.Initialize(InSampleRate, InNumChannels);
		Stretcher.SetSpeedRatio(InRatio);
		const FStretchOutput Out = RunStream(Stretcher, MakeSine(InSampleRate, InNumChannels, NumFrames, Frequency), 1024);

		const FString What = FString::Printf(TEXT("%d Hz, %d ch, ratio %.2f"), InSampleRate, InNumChannels, InRatio);
		// Window length is 20 ms; allow two windows of difference for start-up and the flushed tail.
		const int32 Window = Stretcher.GetLatencyInFrames() - FMath::RoundToInt(0.012f * (float)InSampleRate);
		const double Expected = (double)NumFrames / (double)InRatio;
		InTest.TestTrue(FString::Printf(TEXT("%s: output length %d is close to %.0f"), *What, Out.NumFrames(), Expected), FMath::Abs((double)Out.NumFrames() - Expected) <= 2.0 * Window);

		// Pitch: the rising zero crossing rate in the steady middle part equals the input frequency.
		const int32 From = 2 * Window;
		const int32 To = Out.NumFrames() - 3 * Window;
		if (InTest.TestTrue(FString::Printf(TEXT("%s: enough output to measure"), *What), To - From > InSampleRate / 10))
		{
			for(int32 c = 0; c < InNumChannels; ++c)
			{
				const double Measured = (double)CountRisingZeroCrossings(Out, c, From, To) * (double)InSampleRate / (double)(To - From);
				InTest.TestTrue(FString::Printf(TEXT("%s: channel %d frequency %.1f Hz stays near 440 Hz"), *What, c, Measured), FMath::Abs(Measured - Frequency) <= Frequency * 0.03);
			}
		}
	}
}

using namespace ElectraTimeStretchTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchConfigTest, "Media.Electra.Contract.TimeStretch.ConfigurationAndClamping", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchConfigTest::RunTest(const FString& Parameters)
{
	FWSOLATimeStretcher Stretcher;
	TestFalse(TEXT("Not initialized before Initialize"), Stretcher.IsInitialized());
	TestEqual(TEXT("No output before Initialize"), Stretcher.GetNumAvailableFrames(), 0);
	TestTrue(TEXT("No sample pointer before Initialize"), Stretcher.GetProcessedSamples() == nullptr);
	TestTrue(TEXT("No frame map before Initialize"), Stretcher.GetInputFrameMap() == nullptr);
	// Flush and Reset on an uninitialized object are no-ops.
	Stretcher.Flush();
	Stretcher.Reset();
	Stretcher.ConsumeFrames(10);
	TestFalse(TEXT("Still not initialized"), Stretcher.IsInitialized());

	TestEqual(TEXT("Default ratio is 1"), Stretcher.GetSpeedRatio(), 1.0f);
	TestTrue(TEXT("Transient preservation is on by default"), Stretcher.GetTransientPreservation());
	Stretcher.SetTransientPreservation(false);
	TestFalse(TEXT("Transient preservation can be turned off"), Stretcher.GetTransientPreservation());

	Stretcher.SetSpeedRatio(10.0f);
	TestEqual(TEXT("Ratio above 4 clamps to 4"), Stretcher.GetSpeedRatio(), FWSOLATimeStretcher::MaxRatio);
	Stretcher.SetSpeedRatio(0.1f);
	TestEqual(TEXT("Ratio below 0.25 clamps to 0.25"), Stretcher.GetSpeedRatio(), FWSOLATimeStretcher::MinRatio);
	Stretcher.SetSpeedRatio(0.0f);
	TestEqual(TEXT("Zero ratio clamps to 0.25"), Stretcher.GetSpeedRatio(), FWSOLATimeStretcher::MinRatio);
	Stretcher.SetSpeedRatio(-2.0f);
	TestEqual(TEXT("Negative ratio clamps to 0.25"), Stretcher.GetSpeedRatio(), FWSOLATimeStretcher::MinRatio);
	Stretcher.SetSpeedRatio(1.5f);

	Stretcher.Initialize(48000, 2);
	TestTrue(TEXT("Initialized"), Stretcher.IsInitialized());
	TestEqual(TEXT("Initialize keeps the ratio"), Stretcher.GetSpeedRatio(), 1.5f);
	TestEqual(TEXT("Sample rate"), Stretcher.GetSampleRate(), 48000);
	TestEqual(TEXT("Channels"), Stretcher.GetNumChannels(), 2);
	TestEqual(TEXT("No passthrough channels by default"), Stretcher.GetNumPassthroughChannels(), 0);
	TestEqual(TEXT("All channels processed"), Stretcher.GetNumProcessedChannels(), 2);
	// 20 ms window (960) plus 12 ms search tolerance (576) at 48 kHz.
	TestEqual(TEXT("Latency at 48 kHz"), Stretcher.GetLatencyInFrames(), 960 + 576);
	TestEqual(TEXT("Nothing available after Initialize"), Stretcher.GetNumAvailableFrames(), 0);
	Stretcher.PushFrames(nullptr, 0);
	TestEqual(TEXT("Pushing zero frames does nothing"), Stretcher.GetNumAvailableFrames(), 0);

	Stretcher.Initialize(44100, 6);
	// 882 window plus 529 tolerance at 44.1 kHz.
	TestEqual(TEXT("Latency at 44.1 kHz"), Stretcher.GetLatencyInFrames(), 882 + 529);

	Stretcher.Initialize(8000, 1);
	// The window has a floor of 256 frames for low rates; the tolerance is 96 frames.
	TestEqual(TEXT("Latency at 8 kHz uses the window floor"), Stretcher.GetLatencyInFrames(), 256 + 96);

	Stretcher.Initialize(48000, 3, 5);
	TestEqual(TEXT("Passthrough channels are clamped to leave one processed channel"), Stretcher.GetNumPassthroughChannels(), 2);
	TestEqual(TEXT("One processed channel"), Stretcher.GetNumProcessedChannels(), 1);
	Stretcher.Initialize(48000, 3, -4);
	TestEqual(TEXT("Negative passthrough count clamps to zero"), Stretcher.GetNumPassthroughChannels(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchUnitRateTest, "Media.Electra.Contract.TimeStretch.UnitRateReproducesInput", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchUnitRateTest::RunTest(const FString& Parameters)
{
	const int32 NumFrames = 48000;
	const TArray<float> Input = MakeNoise(2, NumFrames, 1234);
	FWSOLATimeStretcher Stretcher;
	Stretcher.Initialize(48000, 2);
	Stretcher.SetSpeedRatio(1.0f);
	const FStretchOutput Out = RunStream(Stretcher, Input, 4800);

	// At ratio 1 the best alignment is always the natural continuation, so overlap-add rebuilds the input.
	TestTrue(TEXT("At least as many frames as were pushed"), Out.NumFrames() >= NumFrames);
	TestTrue(TEXT("At most one extra window"), Out.NumFrames() <= NumFrames + 960);
	float MaxDiff = 0.0f;
	// Frame 0 has zero window weight and is output as 0.
	for(int32 i = 2; i < NumFrames * 2 && i < Out.Samples.Num(); ++i)
	{
		MaxDiff = FMath::Max(MaxDiff, FMath::Abs(Out.Samples[i] - Input[i]));
	}
	TestTrue(FString::Printf(TEXT("Output equals input (max difference %g)"), MaxDiff), MaxDiff < 1.0e-3f);
	float TailMax = 0.0f;
	for(int32 i = NumFrames * 2; i < Out.Samples.Num(); ++i)
	{
		TailMax = FMath::Max(TailMax, FMath::Abs(Out.Samples[i]));
	}
	TestTrue(TEXT("Frames after the end of input are silent"), TailMax < 1.0e-6f);

	// The frame map advances by exactly the ratio per output frame.
	bool bMapOk = Out.FrameMap.Num() == Out.NumFrames();
	for(int32 i = 0; bMapOk && i < Out.FrameMap.Num(); ++i)
	{
		bMapOk = FMath::Abs(Out.FrameMap[i] - (double)i) < 1.0e-6;
	}
	TestTrue(TEXT("Frame map is the identity at ratio 1"), bMapOk);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchStereo48Test, "Media.Electra.Contract.TimeStretch.StereoLengthAndPitch48k", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchStereo48Test::RunTest(const FString& Parameters)
{
	const float Ratios[] = { 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };
	for(const float Ratio : Ratios)
	{
		CheckLengthAndPitch(*this, 48000, 2, Ratio);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchMono44Test, "Media.Electra.Contract.TimeStretch.MonoLengthAndPitch44k", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchMono44Test::RunTest(const FString& Parameters)
{
	const float Ratios[] = { 0.5f, 0.75f, 1.25f, 2.0f };
	for(const float Ratio : Ratios)
	{
		CheckLengthAndPitch(*this, 44100, 1, Ratio);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchSixChannelTest, "Media.Electra.Contract.TimeStretch.SixChannelsStayInStep", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchSixChannelTest::RunTest(const FString& Parameters)
{
	CheckLengthAndPitch(*this, 48000, 6, 1.5f);

	// Identical content in all channels must come out identical in all channels (one shared alignment).
	const int32 NumFrames = 24000;
	TArray<float> Mono = MakeNoise(1, NumFrames, 77);
	TArray<float> Input;
	Input.SetNumUninitialized(NumFrames * 6);
	for(int32 i = 0; i < NumFrames; ++i)
	{
		for(int32 c = 0; c < 6; ++c)
		{
			Input[i * 6 + c] = Mono[i];
		}
	}
	FWSOLATimeStretcher Stretcher;
	Stretcher.Initialize(48000, 6);
	Stretcher.SetSpeedRatio(0.75f);
	const FStretchOutput Out = RunStream(Stretcher, Input, 2000);
	float MaxDiff = 0.0f;
	for(int32 i = 0; i < Out.NumFrames(); ++i)
	{
		for(int32 c = 1; c < 6; ++c)
		{
			MaxDiff = FMath::Max(MaxDiff, FMath::Abs(Out.Samples[i * 6 + c] - Out.Samples[i * 6]));
		}
	}
	TestTrue(TEXT("Output produced"), Out.NumFrames() > NumFrames);
	TestTrue(FString::Printf(TEXT("All six channels equal (max difference %g)"), MaxDiff), MaxDiff < 1.0e-6f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchSilenceTest, "Media.Electra.Contract.TimeStretch.SilenceStaysSilent", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchSilenceTest::RunTest(const FString& Parameters)
{
	const int32 NumFrames = 24000;
	TArray<float> Input;
	Input.SetNumZeroed(NumFrames * 2);
	const float Ratios[] = { 0.5f, 1.0f, 2.0f };
	for(const float Ratio : Ratios)
	{
		FWSOLATimeStretcher Stretcher;
		Stretcher.Initialize(48000, 2);
		Stretcher.SetSpeedRatio(Ratio);
		const FStretchOutput Out = RunStream(Stretcher, Input, 3000);
		float MaxAbs = 0.0f;
		bool bFinite = true;
		for(const float V : Out.Samples)
		{
			MaxAbs = FMath::Max(MaxAbs, FMath::Abs(V));
			bFinite = bFinite && FMath::IsFinite(V);
		}
		TestTrue(FString::Printf(TEXT("Ratio %.1f: all output finite"), Ratio), bFinite);
		TestEqual(FString::Printf(TEXT("Ratio %.1f: silence in, silence out"), Ratio), MaxAbs, 0.0f);
		const double Expected = (double)NumFrames / (double)Ratio;
		TestTrue(FString::Printf(TEXT("Ratio %.1f: silent output still has the stretched length (%d vs %.0f)"), Ratio, Out.NumFrames(), Expected), FMath::Abs((double)Out.NumFrames() - Expected) <= 2.0 * 960.0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchRateChangeTest, "Media.Electra.Contract.TimeStretch.RateChangeMidStream", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchRateChangeTest::RunTest(const FString& Parameters)
{
	const int32 Half = 24000;
	const TArray<float> Input = MakeSine(48000, 2, Half * 2, 300.0);
	FWSOLATimeStretcher Stretcher;
	Stretcher.Initialize(48000, 2);
	Stretcher.SetSpeedRatio(1.0f);
	FStretchOutput Out;
	Out.NumChannels = 2;
	Stretcher.PushFrames(Input.GetData(), Half);
	DrainAvailable(Stretcher, Out);
	const int32 FramesAtUnitRate = Out.NumFrames();
	Stretcher.SetSpeedRatio(2.0f);
	Stretcher.PushFrames(Input.GetData() + Half * 2, Half);
	DrainAvailable(Stretcher, Out);
	Stretcher.Flush();
	DrainAvailable(Stretcher, Out);

	// About half a second at ratio 1 plus half a second at ratio 2 (quarter of a second of output).
	const double Expected = (double)Half + (double)Half / 2.0;
	TestTrue(FString::Printf(TEXT("Output length %d close to %.0f"), Out.NumFrames(), Expected), FMath::Abs((double)Out.NumFrames() - Expected) <= 2.0 * 1536.0);
	TestTrue(TEXT("Output before the change is in progress"), FramesAtUnitRate > 0 && FramesAtUnitRate <= Half);

	if (TestEqual(TEXT("One map entry per output frame"), Out.FrameMap.Num(), Out.NumFrames()) && Out.FrameMap.Num() > 10)
	{
		bool bMonotonic = true;
		for(int32 i = 1; i < Out.FrameMap.Num(); ++i)
		{
			bMonotonic = bMonotonic && Out.FrameMap[i] >= Out.FrameMap[i - 1];
		}
		TestTrue(TEXT("Frame map is monotonic"), bMonotonic);
		TestEqual(TEXT("Map step is 1 at the start"), Out.FrameMap[2] - Out.FrameMap[1], 1.0);
		const int32 Last = Out.FrameMap.Num() - 1;
		TestEqual(TEXT("Map step is 2 at the end"), Out.FrameMap[Last] - Out.FrameMap[Last - 1], 2.0);
		TestTrue(TEXT("Map covers about the whole input"), FMath::Abs(Out.FrameMap[Last] - (double)(Half * 2)) <= 2.0 * 1536.0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchChunkingTest, "Media.Electra.Contract.TimeStretch.SmallBlocksMatchOneBlock", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchChunkingTest::RunTest(const FString& Parameters)
{
	const int32 NumFrames = 24000;
	const TArray<float> Input = MakeNoise(2, NumFrames, 4321);
	auto Run = [&Input](int32 InChunk) -> FStretchOutput
	{
		FWSOLATimeStretcher Stretcher;
		Stretcher.Initialize(48000, 2);
		Stretcher.SetSpeedRatio(1.25f);
		return RunStream(Stretcher, Input, InChunk);
	};
	const FStretchOutput OneBlock = Run(NumFrames);
	const FStretchOutput SingleFrames = Run(1);
	const FStretchOutput OddBlocks = Run(7);
	TestTrue(TEXT("Output produced"), OneBlock.NumFrames() > 0);
	TestEqual(TEXT("Single frame pushes give the same length"), SingleFrames.NumFrames(), OneBlock.NumFrames());
	TestEqual(TEXT("7 frame pushes give the same length"), OddBlocks.NumFrames(), OneBlock.NumFrames());
	TestTrue(TEXT("Single frame pushes give the same samples"), MaxAbsDifference(SingleFrames, OneBlock) < 1.0e-5f);
	TestTrue(TEXT("7 frame pushes give the same samples"), MaxAbsDifference(OddBlocks, OneBlock) < 1.0e-5f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchFlushTest, "Media.Electra.Contract.TimeStretch.FlushReturnsTail", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchFlushTest::RunTest(const FString& Parameters)
{
	const int32 NumFrames = 12000;
	const TArray<float> Input = MakeNoise(1, NumFrames, 99);
	FWSOLATimeStretcher Stretcher;
	Stretcher.Initialize(48000, 1);
	Stretcher.SetSpeedRatio(1.0f);
	Stretcher.Flush();
	TestEqual(TEXT("Flush with nothing pushed produces nothing"), Stretcher.GetNumAvailableFrames(), 0);

	Stretcher.PushFrames(Input.GetData(), NumFrames);
	const int32 BeforeFlush = Stretcher.GetNumAvailableFrames();
	TestTrue(TEXT("Output held back by the lookahead"), BeforeFlush > 0 && BeforeFlush <= NumFrames - 960);
	Stretcher.Flush();
	const int32 AfterFlush = Stretcher.GetNumAvailableFrames();
	TestTrue(TEXT("Flush adds the held back tail"), AfterFlush >= NumFrames);
	TestTrue(TEXT("Flush adds at most a window of padding"), AfterFlush <= NumFrames + 960);
	const float* Samples = Stretcher.GetProcessedSamples();
	if (TestNotNull(TEXT("Samples after flush"), Samples) && AfterFlush >= NumFrames)
	{
		TestTrue(TEXT("Last input frame is in the flushed output"), FMath::Abs(Samples[NumFrames - 1] - Input[NumFrames - 1]) < 1.0e-3f);
	}
	Stretcher.Flush();
	TestEqual(TEXT("A second flush adds nothing"), Stretcher.GetNumAvailableFrames(), AfterFlush);

	// Partial consume keeps the rest readable and the map in step.
	Stretcher.ConsumeFrames(100);
	TestEqual(TEXT("Partial consume"), Stretcher.GetNumAvailableFrames(), AfterFlush - 100);
	const double* Map = Stretcher.GetInputFrameMap();
	if (TestNotNull(TEXT("Map after partial consume"), Map))
	{
		TestEqual(TEXT("Map follows the consumed position"), Map[0], 100.0);
	}
	Stretcher.ConsumeFrames(AfterFlush * 2);
	TestEqual(TEXT("Consuming more than available empties the output"), Stretcher.GetNumAvailableFrames(), 0);
	TestTrue(TEXT("No samples when empty"), Stretcher.GetProcessedSamples() == nullptr);
	TestTrue(TEXT("No map when empty"), Stretcher.GetInputFrameMap() == nullptr);

	// A new stream after Flush starts its frame map at zero again.
	Stretcher.PushFrames(Input.GetData(), NumFrames);
	Map = Stretcher.GetInputFrameMap();
	if (TestNotNull(TEXT("Map for the next stream"), Map))
	{
		TestEqual(TEXT("Map restarts after flush"), Map[0], 0.0);
	}

	// A stream shorter than one window still comes out on flush.
	FWSOLATimeStretcher Tiny;
	Tiny.Initialize(48000, 1);
	Tiny.PushFrames(Input.GetData(), 100);
	TestEqual(TEXT("Tiny stream: nothing before flush"), Tiny.GetNumAvailableFrames(), 0);
	Tiny.Flush();
	const float* TinySamples = Tiny.GetProcessedSamples();
	if (TinySamples == nullptr || Tiny.GetNumAvailableFrames() < 100)
	{
		AddError(TEXT("Tiny stream: no output after flush"));
	}
	else
	{
		float MaxDiff = 0.0f;
		for(int32 i = 1; i < 100; ++i)
		{
			MaxDiff = FMath::Max(MaxDiff, FMath::Abs(TinySamples[i] - Input[i]));
		}
		TestTrue(TEXT("Tiny stream: content preserved"), MaxDiff < 1.0e-3f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchResetTest, "Media.Electra.Contract.TimeStretch.ResetClearsState", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchResetTest::RunTest(const FString& Parameters)
{
	const int32 NumFrames = 24000;
	const TArray<float> Input = MakeSine(48000, 2, NumFrames, 523.0);
	const TArray<float> Other = MakeNoise(2, NumFrames, 5);

	FWSOLATimeStretcher Fresh;
	Fresh.Initialize(48000, 2);
	Fresh.SetSpeedRatio(0.75f);
	const FStretchOutput Reference = RunStream(Fresh, Input, 512);

	FWSOLATimeStretcher Used;
	Used.Initialize(48000, 2);
	Used.SetSpeedRatio(0.75f);
	Used.PushFrames(Other.GetData(), NumFrames / 2);
	TestTrue(TEXT("Output pending before reset"), Used.GetNumAvailableFrames() > 0);
	Used.Reset();
	TestEqual(TEXT("Reset drops pending output"), Used.GetNumAvailableFrames(), 0);
	TestTrue(TEXT("No samples after reset"), Used.GetProcessedSamples() == nullptr);
	TestTrue(TEXT("No map after reset"), Used.GetInputFrameMap() == nullptr);
	TestEqual(TEXT("Reset keeps the ratio"), Used.GetSpeedRatio(), 0.75f);
	TestEqual(TEXT("Reset keeps the channel count"), Used.GetNumChannels(), 2);
	Used.Flush();
	TestEqual(TEXT("Flush right after reset produces nothing"), Used.GetNumAvailableFrames(), 0);

	const FStretchOutput AfterReset = RunStream(Used, Input, 512);
	TestEqual(TEXT("Same length as a fresh stretcher"), AfterReset.NumFrames(), Reference.NumFrames());
	TestTrue(TEXT("Same samples as a fresh stretcher"), MaxAbsDifference(AfterReset, Reference) < 1.0e-6f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchPassthroughTest, "Media.Electra.Contract.TimeStretch.PassthroughChannelCopiedVerbatim", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchPassthroughTest::RunTest(const FString& Parameters)
{
	// Channel 0 is audio, channel 1 carries the input frame index as control data.
	const int32 NumFrames = 24000;
	const TArray<float> Audio = MakeNoise(1, NumFrames, 31);
	TArray<float> Input;
	Input.SetNumUninitialized(NumFrames * 2);
	for(int32 i = 0; i < NumFrames; ++i)
	{
		Input[i * 2 + 0] = Audio[i];
		Input[i * 2 + 1] = (float)(i + 1);
	}
	const float Ratios[] = { 0.75f, 1.5f };
	for(const float Ratio : Ratios)
	{
		FWSOLATimeStretcher Stretcher;
		Stretcher.Initialize(48000, 2, 1);
		Stretcher.SetSpeedRatio(Ratio);
		const FStretchOutput Out = RunStream(Stretcher, Input, 1000);
		const int32 Hop = 480;
		const int32 NumHops = Out.NumFrames() / Hop;
		TestTrue(FString::Printf(TEXT("Ratio %.2f: output produced"), Ratio), NumHops > 4);
		bool bVerbatim = true;
		bool bContiguous = true;
		float LastHopStart = 0.0f;
		bool bForward = true;
		// The last hops, produced while draining, may reach into the zero padding added by Flush.
		for(int32 h = 0; h < NumHops - 5; ++h)
		{
			const float First = Out.Samples[(h * Hop) * 2 + 1];
			for(int32 i = 0; i < Hop; ++i)
			{
				const float V = Out.Samples[(h * Hop + i) * 2 + 1];
				bVerbatim = bVerbatim && V == FMath::RoundToFloat(V) && V >= 1.0f && V <= (float)NumFrames;
				bContiguous = bContiguous && V == First + (float)i;
			}
			bForward = bForward && (h == 0 || First > LastHopStart);
			LastHopStart = First;
		}
		TestTrue(FString::Printf(TEXT("Ratio %.2f: control values are copied, never blended"), Ratio), bVerbatim);
		TestTrue(FString::Printf(TEXT("Ratio %.2f: each hop is a contiguous block of control frames"), Ratio), bContiguous);
		if (Ratio > 1.0f)
		{
			// When speeding up every hop skips ahead; when slowing down WSOLA may step back to repeat material.
			TestTrue(FString::Printf(TEXT("Ratio %.2f: control blocks move forward through the input"), Ratio), bForward);
		}
		TestTrue(FString::Printf(TEXT("Ratio %.2f: control blocks reach the second half of the input"), Ratio), LastHopStart > (float)(NumFrames / 2));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeStretchTransientTest, "Media.Electra.Contract.TimeStretch.TransientPreservationIsDurationNeutral", ElectraTimeStretchTests::TestFlags)
bool FElectraTimeStretchTransientTest::RunTest(const FString& Parameters)
{
	// Quiet tone with three loud clicks in the first half, then a steady tone so onset debt can be repaid.
	const int32 NumFrames = 48000;
	TArray<float> Input = MakeSine(48000, 1, NumFrames, 220.0, 0.01f);
	FRandomStream Rand(8);
	const int32 ClickStarts[] = { 4800, 9600, 14400 };
	for(const int32 Start : ClickStarts)
	{
		for(int32 i = 0; i < 480; ++i)
		{
			Input[Start + i] += Rand.FRandRange(-0.8f, 0.8f) * (1.0f - (float)i / 480.0f);
		}
	}
	auto Run = [&Input](bool bPreserve) -> FStretchOutput
	{
		FWSOLATimeStretcher Stretcher;
		Stretcher.Initialize(48000, 1);
		Stretcher.SetSpeedRatio(0.5f);
		Stretcher.SetTransientPreservation(bPreserve);
		return RunStream(Stretcher, Input, 960);
	};
	const FStretchOutput With = Run(true);
	const FStretchOutput Without = Run(false);
	TestTrue(TEXT("Output about twice as long"), FMath::Abs((double)Without.NumFrames() - 2.0 * NumFrames) <= 2.0 * 960.0);
	TestTrue(FString::Printf(TEXT("Transient preservation keeps the duration (%d vs %d)"), With.NumFrames(), Without.NumFrames()), FMath::Abs(With.NumFrames() - Without.NumFrames()) <= 2 * 960);
	TestTrue(TEXT("Transient preservation changes how onsets are placed"), MaxAbsDifference(With, Without) > 1.0e-3f);

	// Count how many output hops contain a click peak: plain WSOLA repeats each click when slowing down.
	auto CountLoudHops = [](const FStretchOutput& InOut) -> int32
	{
		int32 Loud = 0;
		for(int32 h = 0; (h + 1) * 480 <= InOut.NumFrames(); ++h)
		{
			float Peak = 0.0f;
			for(int32 i = 0; i < 480; ++i)
			{
				Peak = FMath::Max(Peak, FMath::Abs(InOut.Samples[h * 480 + i]));
			}
			Loud += Peak > 0.3f ? 1 : 0;
		}
		return Loud;
	};
	const int32 LoudWith = CountLoudHops(With);
	const int32 LoudWithout = CountLoudHops(Without);
	TestTrue(FString::Printf(TEXT("Clicks are not repeated more with preservation (%d vs %d loud hops)"), LoudWith, LoudWithout), LoudWith > 0 && LoudWith <= LoudWithout);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
