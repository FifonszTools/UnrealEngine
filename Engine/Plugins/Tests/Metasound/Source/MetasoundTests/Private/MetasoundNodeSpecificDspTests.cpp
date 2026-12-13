// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "AudioTest/AudioTestBufferUtils.h"
#include "AudioTest/AudioTestPerf.h"
#include "AudioTest/AudioTestSignalGenerators.h"
#include "DSP/AlignedBuffer.h"
#include "DSP/FloatArrayMath.h"
#include "MetasoundDataReference.h"
#include "MetasoundFrontendGraph.h"
#include "MetasoundNodeDocumentTestUtils.h"
#include "MetasoundNodeDspTestUtils.h"
#include "MetasoundNodeInterface.h"
#include "MetasoundNodeTestHarness.h"
#include "MetasoundOperatorSettings.h"
#include "MetasoundPrimitives.h"
#include "MetasoundTrigger.h"
#include "MetasoundVertexData.h"
#include "Templates/UniquePtr.h"

#if WITH_DEV_AUTOMATION_TESTS

//////////////////////////////////////////////////////////////////////////
// Directed node-specific tests: one node driven with a known input and checked against expected values the test computes
// itself, plus per-node CPU comparisons. Add a test here when the expectation only holds for one node. Anything that holds
// for every node belongs in the registry-driven sweep in MetasoundNodeDspTests.cpp instead.
//////////////////////////////////////////////////////////////////////////

namespace MetasoundNodeTestsPrivate
{
	namespace SpecificDspInternal
	{
		// Feeds InNode a generated sine and checks its Value output is the sample-by-sample absolute value of that input.
		// FMetasoundAbsNodeDspTest and FMetasoundAbsNodeDocumentDspTest both call this, so the registry node and the graph built
		// from a document are checked against the same expected values.
		bool AbsAudioOutputMatchesAbsOfInput(FAutomationTestBase& InTest, const Metasound::INode& InNode, const TCHAR* InLabel)
		{
			using namespace Metasound;

			const FOperatorSettings& Settings = GetTestOperatorSettings();
			const int32 NumFrames = Settings.GetNumFramesPerBlock();

			Audio::FAlignedFloatBuffer Signal;
			AudioTest::GenerateSineWave(Signal, NumFrames, MonoChannelCount); // Uses AudioTest::SignalDefaults
			if (!InTest.TestEqual(*FString::Printf(TEXT("%s: generated signal fills exactly one block"), InLabel), Signal.Num(), NumFrames))
			{
				return false;
			}

			// Binds Signal so the operator reads this exact buffer instead of a default. The graph inputs carry the node's own pin
			// names, so the same binder works whether InNode is a registry node or a graph.
			FPreparedOperator Op = PrepareOperator(InTest, InNode, Settings, EInputFuzzMode::Default,
				[&Signal](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings) { return BindAudioSignal(Signal, InInputData, InSettings); });

			if (!Op.IsValid())
			{
				// PrepareOperator already logged the failure.
				return false;
			}

			// Fail gracefully rather than assert if the node ever renames its output or changes its type.
			const FAnyDataReference* OutputRef = Op.VertexData.GetOutputs().FindDataReference(TEXT("Value"));
			if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: exposes a Value output vertex"), InLabel), OutputRef))
			{
				return false;
			}
			if (!InTest.TestTrue(*FString::Printf(TEXT("%s: Value output is a float audio buffer"), InLabel), IsDataReferenceOfType<FAudioBuffer>(*OutputRef)))
			{
				return false;
			}

			const TDataReadReference<FAudioBuffer> OutputBuffer = OutputRef->GetDataReadReference<FAudioBuffer>();

			// One block of DSP, which is NumFrames of audio.
			RunNode(Op, 1);

			Audio::FAlignedFloatBuffer Expected;
			Expected.SetNumUninitialized(NumFrames);
			for (int32 Index = 0; Index < NumFrames; ++Index)
			{
				Expected[Index] = FMath::Abs(Signal[Index]);
			}

			// Length comes from the same view as the pointer, rather than pairing it with the stored Num().
			const TArrayView<const float> OutputView = OutputBuffer->GetView();

			Audio::FAlignedFloatBuffer ActualOutput;
			ActualOutput.Append(OutputView.GetData(), OutputView.Num());

			return InTest.TestTrue(*FString::Printf(TEXT("%s: output equals the absolute value of the input"), InLabel),
				AudioTest::BuffersAreNearlyEqual(ActualOutput, Expected, 0.f));
		}

		// Distinct per input and per channel, and no two of them sum to a third, so a channel that picks up the wrong
		// source cannot coincidentally produce the expected total.
		constexpr float MixerIn0Left = 0.125f;
		constexpr float MixerIn0Right = 0.25f;
		constexpr float MixerIn1Left = 0.5f;
		constexpr float MixerIn1Right = 0.0625f;

		// Binds one audio input vertex to a constant. Constants rather than a waveform because these tests are checking
		// where samples land, and a wrong constant is unmistakable where a shifted waveform is not.
		bool BindConstantAudio(Metasound::FInputVertexInterfaceData& InInputData, const Metasound::FOperatorSettings& InSettings, const TCHAR* InVertex, float InValue)
		{
			using namespace Metasound;

			TDataWriteReference<FAudioBuffer> Buffer = TDataWriteReference<FAudioBuffer>::CreateNew(InSettings);
			for (float& Sample : Buffer->GetOrCreateView())
			{
				Sample = InValue;
			}

			InInputData.BindReadVertex(InVertex, Buffer);

			return InInputData.IsVertexBound(InVertex);
		}

		// Looks up an audio output vertex, failing the test rather than asserting if a node renames it or changes its type.
		TOptional<Metasound::FAudioBufferReadRef> TryGetAudioOutput(FAutomationTestBase& InTest, const FPreparedOperator& InOp, const TCHAR* InVertex)
		{
			using namespace Metasound;

			const FAnyDataReference* OutputRef = InOp.VertexData.GetOutputs().FindDataReference(InVertex);
			if (!InTest.TestNotNull(*FString::Printf(TEXT("exposes an output vertex '%s'"), InVertex), OutputRef))
			{
				return {};
			}

			if (!InTest.TestTrue(*FString::Printf(TEXT("output '%s' is a float audio buffer"), InVertex), IsDataReferenceOfType<FAudioBuffer>(*OutputRef)))
			{
				return {};
			}

			return OutputRef->GetDataReadReference<FAudioBuffer>();
		}

		// Checks every sample of a block against one expected value, reporting only the first mismatch so a wrong block
		// does not bury the rest of the run in log lines.
		bool AudioOutputIsConstant(FAutomationTestBase& InTest, TArrayView<const float> InView, float InExpected, const TCHAR* InWhat)
		{
			if (!InTest.TestTrue(*FString::Printf(TEXT("%s: output block is not empty"), InWhat), InView.Num() > 0))
			{
				return false;
			}

			for (int32 Index = 0; Index < InView.Num(); ++Index)
			{
				if (!FMath::IsNearlyEqual(InView[Index], InExpected, UE_KINDA_SMALL_NUMBER))
				{
					InTest.AddError(FString::Printf(TEXT("%s: sample %d is %f, expected %f"), InWhat, Index, InView[Index], InExpected));

					return false;
				}
			}

			return true;
		}

		// A Trigger Accumulate operator with every trigger input and Auto Reset bound to refs the test drives block by block.
		struct FTriggerAccumulatorUnderTest
		{
			FPreparedOperator Op;
			TArray<Metasound::FTriggerWriteRef> Inputs;
			TOptional<Metasound::FTriggerReadRef> Output;

			bool IsValid() const { return Op.IsValid() && Op.Execute && Output.IsSet(); }

			// Fires InInputIndices at InFrame for one block and returns how many times Out fired. Executes directly instead of
			// through RunNode, since the trigger output's PostExecute would advance past the block being read.
			int32 RunBlock(TConstArrayView<int32> InInputIndices, int32 InFrame)
			{
				for (Metasound::FTriggerWriteRef& Input : Inputs)
				{
					Input->AdvanceBlock();
				}

				for (const int32 InputIndex : InInputIndices)
				{
					Inputs[InputIndex]->TriggerFrame(InFrame);
				}

				Op.Execute(Op.Operator.Get());

				return (*Output)->NumTriggeredInBlock();
			}

			int32 GetFirstOutputFrame() const
			{
				return (*Output)->First();
			}
		};

		// InInputNames are the node's trigger inputs in order, since the old and configurable nodes name them differently.
		FTriggerAccumulatorUnderTest PrepareTriggerAccumulator(FAutomationTestBase& InTest, const Metasound::INode& InNode, TConstArrayView<FName> InInputNames, bool bInAutoReset)
		{
			using namespace Metasound;

			FTriggerAccumulatorUnderTest Result;
			TArray<FTriggerWriteRef>& Inputs = Result.Inputs;

			Result.Op = PrepareOperator(InTest, InNode, GetTestOperatorSettings(), EInputFuzzMode::Default,
				[&InTest, &Inputs, InInputNames, bInAutoReset](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings)
				{
					for (const FName& InputName : InInputNames)
					{
						FTriggerWriteRef Trigger = FTriggerWriteRef::CreateNew(InSettings);
						InInputData.BindReadVertex(InputName, Trigger);
						if (!InInputData.IsVertexBound(InputName))
						{
							InTest.AddError(FString::Printf(TEXT("Trigger Accumulate has no trigger input '%s'"), *InputName.ToString()));

							return false;
						}

						Inputs.Add(MoveTemp(Trigger));
					}

					FBoolWriteRef AutoReset = FBoolWriteRef::CreateNew(bInAutoReset);
					InInputData.BindReadVertex(TEXT("Auto Reset"), AutoReset);

					return InInputData.IsVertexBound(TEXT("Auto Reset"));
				});

			if (!Result.Op.IsValid())
			{
				// PrepareOperator already logged the failure.
				return Result;
			}

			const FAnyDataReference* OutputRef = Result.Op.VertexData.GetOutputs().FindDataReference(TEXT("Out"));
			if (InTest.TestNotNull(TEXT("Trigger Accumulate exposes an Out vertex"), OutputRef)
				&& InTest.TestTrue(TEXT("Trigger Accumulate Out is a trigger"), IsDataReferenceOfType<FTrigger>(*OutputRef)))
			{
				Result.Output = OutputRef->GetDataReadReference<FTrigger>();
			}

			return Result;
		}

		// Out stays quiet until every input has fired at least once, fires on the frame the last one arrives, then stays latched
		// until reset. With Auto Reset the count clears on firing, so the same sequence fires again.
		bool TriggerAccumulatorLatchesAndAutoResets(FAutomationTestBase& InTest, const Metasound::INode& InNode, TConstArrayView<FName> InInputNames, const TCHAR* InLabel)
		{
			checkf(InInputNames.Num() >= 2, TEXT("Needs an input held back from the rest to tell waiting apart from firing"));

			const int32 NumFrames = GetTestOperatorSettings().GetNumFramesPerBlock();

			TArray<int32> AllInputs;
			for (int32 Index = 0; Index < InInputNames.Num(); ++Index)
			{
				AllInputs.Add(Index);
			}

			const TArray<int32> AllButLastInput(AllInputs.GetData(), AllInputs.Num() - 1);
			const TArray<int32> LastInput{ AllInputs.Last() };

			// Distinct per block, so an output carried over from an earlier block cannot land on the expected frame.
			const int32 WaitingFrame = NumFrames / 5;
			const int32 CompletingFrame = NumFrames / 3;
			const int32 LatchedFrame = NumFrames / 2;

			bool bPassed = true;

			{
				FTriggerAccumulatorUnderTest Accumulator = PrepareTriggerAccumulator(InTest, InNode, InInputNames, false);
				if (!Accumulator.IsValid())
				{
					return false;
				}

				bPassed = InTest.TestEqual(FString::Printf(TEXT("%s: does not fire while an input is still waiting"), InLabel),
					Accumulator.RunBlock(AllButLastInput, WaitingFrame), 0) && bPassed;

				if (InTest.TestEqual(FString::Printf(TEXT("%s: fires once when the last input arrives"), InLabel),
					Accumulator.RunBlock(LastInput, CompletingFrame), 1))
				{
					bPassed = InTest.TestEqual(FString::Printf(TEXT("%s: fires on the frame the last input arrives"), InLabel),
						Accumulator.GetFirstOutputFrame(), CompletingFrame) && bPassed;
				}
				else
				{
					bPassed = false;
				}

				bPassed = InTest.TestEqual(FString::Printf(TEXT("%s: stays latched without Auto Reset"), InLabel),
					Accumulator.RunBlock(AllInputs, LatchedFrame), 0) && bPassed;
			}

			{
				FTriggerAccumulatorUnderTest Accumulator = PrepareTriggerAccumulator(InTest, InNode, InInputNames, true);
				if (!Accumulator.IsValid())
				{
					return false;
				}

				for (const int32 Frame : { CompletingFrame, LatchedFrame })
				{
					if (InTest.TestEqual(FString::Printf(TEXT("%s: with Auto Reset, fires once each time every input fires"), InLabel),
						Accumulator.RunBlock(AllInputs, Frame), 1))
					{
						bPassed = InTest.TestEqual(FString::Printf(TEXT("%s: with Auto Reset, fires on the frame the inputs complete"), InLabel),
							Accumulator.GetFirstOutputFrame(), Frame) && bPassed;
					}
					else
					{
						bPassed = false;
					}
				}
			}

			return bPassed;
		}
	}
}

// Abs (Audio) in isolation: feed a known signal, assert the output is its sample-by-sample absolute value.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundAbsNodeDspTest, "Audio.Metasound.Nodes.DSPTests.Abs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundAbsNodeDspTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;

	TUniquePtr<INode> Node = CreateNativeNode(*this, AtVersion({ "AbsoluteValue", "Abs", "Audio" }, 1, 0));
	if (!Node.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	SpecificDspInternal::AbsAudioOutputMatchesAbsOfInput(*this, *Node, TEXT("Abs (Audio) operator"));

	return true;
}

// The same Abs (Audio) check driven through a minimal document instead of a registry node. The graph FGraphBuilder produces is
// itself an INode, so it goes through the same PrepareOperator and RunNode as the isolated case. A failure here that passes in
// FMetasoundAbsNodeDspTest means the document path is not equivalent to the isolated one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundAbsNodeDocumentDspTest, "Audio.Metasound.Nodes.DSPTests.AbsDocument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundAbsNodeDocumentDspTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;

	const FSingleNodeGraph NodeGraph = BuildSingleNodeGraph(*this, AtVersion({ "AbsoluteValue", "Abs", "Audio" }, 1, 0));
	if (!NodeGraph.IsValid())
	{
		// BuildSingleNodeGraph already logged the step that failed.
		return false;
	}

	SpecificDspInternal::AbsAudioOutputMatchesAbsOfInput(*this, *NodeGraph.Graph, TEXT("Abs (Audio) through a document"));

	return true;
}

// The same harness on a scalar variant: Abs (Int32) of a negative input returns its magnitude.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundAbsInt32NodeDspTest, "Audio.Metasound.Nodes.DSPTests.AbsInt32", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundAbsInt32NodeDspTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;

	const FOperatorSettings& Settings = GetTestOperatorSettings();

	TUniquePtr<INode> Node = CreateNativeNode(*this, AtVersion({ "AbsoluteValue", "Abs", "Int32" }, 1, 0));
	if (!Node.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	constexpr int32 NegativeInput = -5;
	FPreparedOperator Op = PrepareOperator(*this, *Node, Settings, EInputFuzzMode::Default,
		[NegativeInput](FInputVertexInterfaceData& InInputData, const FOperatorSettings& /* InSettings */)
		{
			TDataWriteReference<int32> InputRef = TDataWriteReference<int32>::CreateNew(NegativeInput);
			InInputData.BindReadVertex(TEXT("Input"), InputRef);

			return InInputData.IsVertexBound(TEXT("Input"));
		});

	if (!Op.IsValid())
	{
		return false;
	}

	RunNode(Op, 1);

	// Fail gracefully rather than assert if the node ever renames its output or changes its type.
	const FAnyDataReference* OutputRef = Op.VertexData.GetOutputs().FindDataReference(TEXT("Value"));
	if (!TestNotNull(TEXT("Abs (Int32) node exposes a Value output vertex"), OutputRef))
	{
		return false;
	}
	if (!TestTrue(TEXT("Abs (Int32) Value output is an int32"), IsDataReferenceOfType<int32>(*OutputRef)))
	{
		return false;
	}

	const TDataReadReference<int32> Output = OutputRef->GetDataReadReference<int32>();
	TestEqual(TEXT("Abs (Int32) returns the input magnitude"), *Output, FMath::Abs(NegativeInput));

	return true;
}

// CPU A/B of candidate vs baseline (both the old Abs node until the replacement exists, so a failure now is just timing
// noise). Grading ratios are CVar-driven (au.PerfTest.Cpu*).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundAbsNodePerfTest, "Audio.Metasound.Nodes.DSPTests.Perf.Abs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FMetasoundAbsNodePerfTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;

	const FOperatorSettings& Settings = GetTestOperatorSettings();
	const int32 NumFrames = Settings.GetNumFramesPerBlock();

	TUniquePtr<INode> BaselineNode = CreateNativeNode(*this, AtVersion({ "AbsoluteValue", "Abs", "Audio" }, 1, 0));
	TUniquePtr<INode> CandidateNode = CreateNativeNode(*this, AtVersion({ "AbsoluteValue", "Abs", "Audio" }, 1, 0));

	if (!BaselineNode.IsValid() || !CandidateNode.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	// Identical input so the two workloads are comparable.
	Audio::FAlignedFloatBuffer Signal;
	AudioTest::GenerateSineWave(Signal, NumFrames, MonoChannelCount); // Uses AudioTest::SignalDefaults

	// Build once so the benchmark measures steady-state Execute, not construction. A fresh binder per node since the initializer is move-only.
	FPreparedOperator BaselineOp = PrepareOperator(*this, *BaselineNode, Settings, EInputFuzzMode::Default,
		[&Signal](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings) { return BindAudioSignal(Signal, InInputData, InSettings); });
	FPreparedOperator CandidateOp = PrepareOperator(*this, *CandidateNode, Settings, EInputFuzzMode::Default,
		[&Signal](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings) { return BindAudioSignal(Signal, InInputData, InSettings); });
	if (!BaselineOp.IsValid() || !CandidateOp.IsValid())
	{
		return false;
	}

	// Size the batch off the baseline, same count for both so the ratio is fair.
	const int32 BlocksPerIteration = CalibrateBlockCount([&BaselineOp]() { RunNode(BaselineOp, 1); });

	// Both sides replay the same hot block, which makes the absolute timings optimistic, but the candidate-versus-baseline
	// ratio holds since the advantage is shared.
	const AudioTest::FAudioPerfVerdict Verdict = AudioTest::RunAndCompare(PerfNumIterations, PerfNumWarmupIterations,
		[&BaselineOp, BlocksPerIteration]() { RunNode(BaselineOp, BlocksPerIteration); },
		[&CandidateOp, BlocksPerIteration]() { RunNode(CandidateOp, BlocksPerIteration); });

	AddInfo(FString::Printf(TEXT("Abs node perf (%d blocks/iteration): %s"), BlocksPerIteration, *AudioTest::ToReportString(Verdict)));

	TestTrue(TEXT("Candidate node is not a CPU regression versus the baseline"), Verdict.IsAcceptable());

	return true;
}

// Audio Mixer (Stereo, 2) with a different constant on each of its four input channels: the sums have to stay on their own
// side. The operator takes each output view once and then indexes that cache per channel while mixing every later input, so
// a wrong index would mix one channel's audio into the other. The registry sweep builds and executes this node but never
// looks at a sample value, so nothing else in the suite would notice.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundAudioMixerStereoRoutingTest, "Audio.Metasound.Nodes.DSPTests.AudioMixerStereoRouting", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundAudioMixerStereoRoutingTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;
	using namespace MetasoundNodeTestsPrivate::SpecificDspInternal;

	const FOperatorSettings& Settings = GetTestOperatorSettings();

	TUniquePtr<INode> Node = CreateNativeNode(*this, AtVersion(FNodeClassName{ "AudioMixer", "Audio Mixer (Stereo, 2)", FName() }, 1, 0));
	if (!Node.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	FPreparedOperator Op = PrepareOperator(*this, *Node, Settings, EInputFuzzMode::Default,
		[](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings)
		{
			return BindConstantAudio(InInputData, InSettings, TEXT("In 0 L"), MixerIn0Left)
				&& BindConstantAudio(InInputData, InSettings, TEXT("In 0 R"), MixerIn0Right)
				&& BindConstantAudio(InInputData, InSettings, TEXT("In 1 L"), MixerIn1Left)
				&& BindConstantAudio(InInputData, InSettings, TEXT("In 1 R"), MixerIn1Right);
		});

	if (!Op.IsValid())
	{
		// PrepareOperator already logged the failure.
		return false;
	}

	// Gains default to 1.0 and the operator latches its previous gains when it is constructed, so the per-input fade is
	// already flat and the expected sum is exact. Two blocks rather than one so a mistake that only shows once the
	// operator is past its first block is still caught.
	RunNode(Op, 2);

	const TOptional<FAudioBufferReadRef> LeftOutput = TryGetAudioOutput(*this, Op, TEXT("Out L"));
	const TOptional<FAudioBufferReadRef> RightOutput = TryGetAudioOutput(*this, Op, TEXT("Out R"));
	if (!LeftOutput.IsSet() || !RightOutput.IsSet())
	{
		return false;
	}

	AudioOutputIsConstant(*this, (*LeftOutput)->GetView(), MixerIn0Left + MixerIn1Left, TEXT("Audio Mixer (Stereo, 2) Out L"));
	AudioOutputIsConstant(*this, (*RightOutput)->GetView(), MixerIn0Right + MixerIn1Right, TEXT("Audio Mixer (Stereo, 2) Out R"));

	return true;
}

// Sample And Hold triggered part way through a block: the frames before the trigger keep the previously held value and the
// frames from the trigger onwards all carry the input sample taken at that exact frame. The fill loop indexes the output
// view from StartFrame, so getting the index base wrong would write the held run at the wrong offset. An untriggered block
// (all the registry sweep does) only ever fills the whole block, where any index base looks correct.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundSampleAndHoldTriggerFrameTest, "Audio.Metasound.Nodes.DSPTests.SampleAndHoldTriggerFrame", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundSampleAndHoldTriggerFrameTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;
	using namespace MetasoundNodeTestsPrivate::SpecificDspInternal;

	const FOperatorSettings& Settings = GetTestOperatorSettings();
	const int32 NumFrames = Settings.GetNumFramesPerBlock();

	// Deliberately not the midpoint, so a run written at a mirrored or halved offset cannot still line up.
	const int32 TriggerFrame = NumFrames / 3;

	TUniquePtr<INode> Node = CreateNativeNode(*this, AtVersion(FNodeClassName{ "SampleAndHold", "Sample And Hold", "Audio" }, 1, 0));
	if (!Node.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	// A ramp starting at zero: the held value identifies which frame it was sampled from, and the pre-trigger expectation
	// is zero whether or not the operator latched a value from frame 0 before the first Execute.
	Audio::FAlignedFloatBuffer Signal;
	Signal.SetNumUninitialized(NumFrames);
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		Signal[Index] = static_cast<float>(Index) / static_cast<float>(NumFrames);
	}

	FPreparedOperator Op = PrepareOperator(*this, *Node, Settings, EInputFuzzMode::Default,
		[&Signal, TriggerFrame](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings)
		{
			if (!BindAudioSignal(Signal, InInputData, InSettings, TEXT("In")))
			{
				return false;
			}

			TDataWriteReference<FTrigger> TriggerRef = TDataWriteReference<FTrigger>::CreateNew(InSettings);
			TriggerRef->TriggerFrame(TriggerFrame);
			InInputData.BindReadVertex(TEXT("Sample And Hold"), TriggerRef);

			return InInputData.IsVertexBound(TEXT("Sample And Hold"));
		});

	if (!Op.IsValid())
	{
		// PrepareOperator already logged the failure.
		return false;
	}

	RunNode(Op, 1);

	const TOptional<FAudioBufferReadRef> Output = TryGetAudioOutput(*this, Op, TEXT("Out"));
	if (!Output.IsSet())
	{
		return false;
	}

	const TArrayView<const float> OutputView = (*Output)->GetView();
	if (!TestEqual(TEXT("Sample And Hold output is one block long"), OutputView.Num(), NumFrames))
	{
		return false;
	}

	const float HeldValue = Signal[TriggerFrame];
	for (int32 Index = 0; Index < OutputView.Num(); ++Index)
	{
		const float ExpectedValue = (Index < TriggerFrame) ? 0.f : HeldValue;
		if (!FMath::IsNearlyEqual(OutputView[Index], ExpectedValue, UE_KINDA_SMALL_NUMBER))
		{
			AddError(FString::Printf(TEXT("Sample And Hold triggered at frame %d: sample %d is %f, expected %f"),
				TriggerFrame, Index, OutputView[Index], ExpectedValue));

			return false;
		}
	}

	return true;
}

// Trigger On Threshold (Audio) on a step input: the output trigger has to land on the exact frame the signal crosses. The
// per-sample scan used to walk a raw pointer and now indexes the view, and an off-by-one there would move the trigger a
// frame without changing anything else that is observable.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundTriggerOnThresholdFrameTest, "Audio.Metasound.Nodes.DSPTests.TriggerOnThresholdFrame", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundTriggerOnThresholdFrameTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;
	using namespace MetasoundNodeTestsPrivate::SpecificDspInternal;

	const FOperatorSettings& Settings = GetTestOperatorSettings();
	const int32 NumFrames = Settings.GetNumFramesPerBlock();
	const int32 CrossFrame = NumFrames / 4;

	TUniquePtr<INode> Node = CreateNativeNode(*this, AtVersion(FNodeClassName{ "UE", "TriggerOnThreshold", "Audio" }, 1, 0));
	if (!Node.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	// A step from silence to full scale, which clears the node's default 0.85 threshold on a rising edge exactly once.
	Audio::FAlignedFloatBuffer Signal;
	Signal.SetNumUninitialized(NumFrames);
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		Signal[Index] = (Index < CrossFrame) ? 0.f : 1.f;
	}

	FPreparedOperator Op = PrepareOperator(*this, *Node, Settings, EInputFuzzMode::Default,
		[&Signal](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings) { return BindAudioSignal(Signal, InInputData, InSettings, TEXT("In")); });

	if (!Op.IsValid())
	{
		// PrepareOperator already logged the failure.
		return false;
	}

	// Execute directly instead of through RunNode: an FTrigger output is post-executable, and that PostExecute advances
	// the block past the frames this test is here to read.
	if (!TestNotNull(TEXT("Trigger On Threshold operator has an execute function"), (void*)Op.Execute))
	{
		return false;
	}
	Op.Execute(Op.Operator.Get());

	const FAnyDataReference* OutputRef = Op.VertexData.GetOutputs().FindDataReference(TEXT("Out"));
	if (!TestNotNull(TEXT("Trigger On Threshold exposes an Out vertex"), OutputRef))
	{
		return false;
	}
	if (!TestTrue(TEXT("Trigger On Threshold Out is a trigger"), IsDataReferenceOfType<FTrigger>(*OutputRef)))
	{
		return false;
	}

	const TDataReadReference<FTrigger> Output = OutputRef->GetDataReadReference<FTrigger>();
	if (!TestEqual(TEXT("Trigger On Threshold fires once for a single crossing"), Output->NumTriggeredInBlock(), 1))
	{
		return false;
	}

	TestEqual(TEXT("Trigger On Threshold fires on the frame the signal crosses"), Output->First(), CrossFrame);

	return true;
}

// Trigger Accumulate's latch and Auto Reset behavior, checked on the old three-input registration and on the configurable
// replacement at three inputs. The equivalence sweep only shows the two agree on fuzzed triggers, which would still pass if
// both were wrong, and fuzzing rarely completes every input in a block.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundTriggerAccumulatorSequenceTest, "Audio.Metasound.Nodes.DSPTests.TriggerAccumulatorSequence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundTriggerAccumulatorSequenceTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;
	using namespace MetasoundNodeTestsPrivate::SpecificDspInternal;

	constexpr uint32 NumInputs = 3;

	TUniquePtr<INode> OldNode = CreateNativeNode(*this, AtVersion(FNodeClassName{ "TriggerAccumulator", "Trigger Accumulate (3)", FName() }, 1, 0));
	if (!OldNode.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	const FName OldInputNames[NumInputs] = { TEXT("In 0"), TEXT("In 1"), TEXT("In 2") };
	TriggerAccumulatorLatchesAndAutoResets(*this, *OldNode, OldInputNames, TEXT("Trigger Accumulate (3)"));

	FNodeUnderTest NewNodeUnderTest = AtHighestVersion(FNodeClassName{ "UE", "Trigger Accumulate", FName() });
	NewNodeUnderTest.SubInterfaceCounts.Add(TEXT("Inputs"), NumInputs);

	// Skipped rather than failed, since a project need not have the plugin carrying the replacement.
	if (!IsNodeClassRegistered(NewNodeUnderTest))
	{
		AddWarning(TEXT("Nothing is registered for the configurable Trigger Accumulate, so only the old registration was checked. Check that the MetaSoundExperimental plugin is loaded."));

		return true;
	}

	TUniquePtr<INode> NewNode = CreateNativeNode(*this, NewNodeUnderTest);
	if (!NewNode.IsValid())
	{
		return false;
	}

	// Sub-interface instance naming: the first instance keeps the bare name, the rest are _1 upwards.
	const FName NewInputNames[NumInputs] = { TEXT("In"), TEXT("In_1"), TEXT("In_2") };
	TriggerAccumulatorLatchesAndAutoResets(*this, *NewNode, NewInputNames, TEXT("Trigger Accumulate (configurable, 3 inputs)"));

	return true;
}

namespace MetasoundNodeTestsPrivate
{
	namespace SpecificDspInternal
	{
		// Multiply (Audio by Float) ramps across each block from the previous block's gain to the current one. Drives InNode with a
		// unity input through a steady block, a block with a changed gain and a block after it, so the output is the gain itself.
		// FMetasoundMultiplyByFloatRampTest runs it on the old registration and on the configurable replacement.
		bool MultiplyByFloatRampsBetweenGains(FAutomationTestBase& InTest, const Metasound::INode& InNode, const TCHAR* InLabel)
		{
			using namespace Metasound;

			constexpr float FirstGain = 0.25f;
			constexpr float SecondGain = 1.5f;

			const FOperatorSettings& Settings = GetTestOperatorSettings();
			const int32 NumFrames = Settings.GetNumFramesPerBlock();

			Audio::FAlignedFloatBuffer Signal;
			Signal.Init(1.0f, NumFrames);

			TDataWriteReference<float> Gain = TDataWriteReference<float>::CreateNew(FirstGain);

			FPreparedOperator Op = PrepareOperator(InTest, InNode, Settings, EInputFuzzMode::Default,
				[&Signal, &Gain](FInputVertexInterfaceData& InInputData, const FOperatorSettings& InSettings)
				{
					if (!BindAudioSignal(Signal, InInputData, InSettings, TEXT("PrimaryOperand")))
					{
						return false;
					}

					InInputData.BindReadVertex(TEXT("AdditionalOperands"), Gain);

					return InInputData.IsVertexBound(TEXT("AdditionalOperands"));
				});

			if (!Op.IsValid())
			{
				// PrepareOperator already logged the failure.
				return false;
			}

			const TOptional<FAudioBufferReadRef> Output = TryGetAudioOutput(InTest, Op, TEXT("Out"));
			if (!Output.IsSet())
			{
				return false;
			}

			// The first block starts its ramp at the gain it already has, so a fresh node does not fade in.
			RunNode(Op, 1);
			if (!AudioOutputIsConstant(InTest, (*Output)->GetView(), FirstGain, *FString::Printf(TEXT("%s: first block at a steady gain"), InLabel)))
			{
				return false;
			}

			// A changed gain fades across the block along the ramp the DSP library produces for the same endpoints.
			*Gain = SecondGain;
			RunNode(Op, 1);

			Audio::FAlignedFloatBuffer Expected;
			Expected.Init(1.0f, NumFrames);
			Audio::ArrayFade(Expected, FirstGain, SecondGain);

			const TArrayView<const float> RampView = (*Output)->GetView();
			Audio::FAlignedFloatBuffer Ramp;
			Ramp.Append(RampView.GetData(), RampView.Num());
			if (!InTest.TestTrue(*FString::Printf(TEXT("%s: the block after a gain change ramps from the old gain to the new one"), InLabel),
				AudioTest::BuffersAreNearlyEqual(Ramp, Expected, 0.f)))
			{
				return false;
			}

			// With the gain held, the ramp has settled.
			RunNode(Op, 1);

			return AudioOutputIsConstant(InTest, (*Output)->GetView(), SecondGain, *FString::Printf(TEXT("%s: the block after the ramp holds the new gain"), InLabel));
		}
	}
}

// The equivalence sweep holds every input fixed for the whole run, so the ramp there is flat and a replacement that applied
// the new gain outright would still pass it. Checked on the old registration and on the configurable Multiply at the Audio by
// Float pairing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundMultiplyByFloatRampTest, "Audio.Metasound.Nodes.DSPTests.MultiplyByFloatRamp", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundMultiplyByFloatRampTest::RunTest(const FString&)
{
	using namespace Metasound;
	using namespace MetasoundNodeTestsPrivate;
	using namespace MetasoundNodeTestsPrivate::SpecificDspInternal;

	TUniquePtr<INode> OldNode = CreateNativeNode(*this, AtVersion(FNodeClassName{ "UE", "Multiply", "Audio by Float" }, 1, 1));
	if (!OldNode.IsValid())
	{
		// CreateNativeNode already logged the failure.
		return false;
	}

	MultiplyByFloatRampsBetweenGains(*this, *OldNode, TEXT("Multiply (Audio by Float)"));

	const FNodeUnderTest NewNodeUnderTest = WithPairing(AtHighestVersion(FNodeClassName{ "UE", "Multiply", "" }), "Audio", "Float");

	// Skipped rather than failed, since a project need not have the plugin carrying the replacement.
	if (!IsNodeClassRegistered(NewNodeUnderTest))
	{
		AddWarning(TEXT("Nothing is registered for the configurable Multiply, so only the old registration was checked. Check that the MetaSoundExperimental plugin is loaded."));

		return true;
	}

	TUniquePtr<INode> NewNode = CreateNativeNode(*this, NewNodeUnderTest);
	if (!NewNode.IsValid())
	{
		return false;
	}

	MultiplyByFloatRampsBetweenGains(*this, *NewNode, TEXT("Multiply (configurable, Audio by Float)"));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
