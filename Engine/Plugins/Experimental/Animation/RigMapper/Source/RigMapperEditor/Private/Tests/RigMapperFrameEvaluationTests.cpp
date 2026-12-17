// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RigMapperDefinitionService.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "RigMapperDefinition.h"
#include "RigMapperEditorGraphUtils.h"
#include "RigMapperGraph/RigMapperDefinitionEditorGraph.h"
#include "UObject/Package.h"

#include <limits>

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperFrameEvaluationTest, "RigMapper.DefinitionLifecycle.FrameEvaluation.Parity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperFrameEvaluationTest::RunTest(const FString& Parameters)
{
	URigMapperDefinition* Definition = NewObject<URigMapperDefinition>();
	Definition->Inputs.Add(TEXT("Jaw"));
	Definition->Outputs.Add(TEXT("Open"), TEXT("Jaw"));
	const uint32 Before = Definition->ComputeContentHash();
	TArray<FRigMapperScriptInputFrame> Frames;
	Frames.SetNum(4);
	Frames[0].Inputs = { { TEXT("Jaw"), 0.75 } };
	Frames[2].Inputs = { { TEXT("Jaw"), 0.0 }, { TEXT("Unknown"), 1.0 } };
	Frames[3].Inputs = { { TEXT("Jaw"), 0.25 } };
	const FRigMapperScriptFrameBatchResult Batch = URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames);
	if (!TestTrue(*Batch.Status, Batch.bSucceeded) || !TestEqual(TEXT("Frame count"), Batch.Frames.Num(), Frames.Num()))
	{
		return false;
	}
	for (int32 Index = 0; Index < Frames.Num(); ++Index)
	{
		const FRigMapperScriptEvaluateResult Single = URigMapperDefinitionService::EvaluateDefinition(Definition, Frames[Index].Inputs);
		const FRigMapperScriptEvaluateResult& Actual = Batch.Frames[Index];
		TestTrue(TEXT("Evaluated saved data"), Actual.bSucceeded && !Actual.bFromEditorGraph);
		TestEqual(TEXT("Validity"), Actual.bValid, Single.bValid);
		TestEqual(TEXT("Frame diagnostics"), Actual.Status, Single.Status);
		if (TestEqual(TEXT("Output count"), Actual.Outputs.Num(), Single.Outputs.Num()) && !Single.Outputs.IsEmpty())
		{
			TestEqual(TEXT("Output name"), Actual.Outputs[0].Name, Single.Outputs[0].Name);
			TestEqual(TEXT("Output value"), Actual.Outputs[0].Value, Single.Outputs[0].Value);
		}
	}
	TestTrue(TEXT("Missing input did not inherit previous value"), Batch.Frames[1].Outputs.IsEmpty());
	TestEqual(TEXT("Explicit zero is set"), Batch.Frames[2].Outputs.Num(), 1);
	TestEqual(TEXT("Definition unchanged"), Definition->ComputeContentHash(), Before);
	TestNull(TEXT("Read did not create a graph"), UE::RigMapper::EditorGraph::FindInitializedGraph(Definition));
	URigMapperDefinitionEditorGraph* Graph = UE::RigMapper::EditorGraph::GetOrCreateInitializedGraph(Definition, false);
	if (!TestNotNull(TEXT("Initialized editor graph"), Graph))
	{
		return false;
	}
	const FRigMapperScriptFrameBatchResult Live = URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames);
	if (TestTrue(TEXT("Graph snapshot evaluated"), Live.bSucceeded && Live.Frames.Num() == Frames.Num()))
	{
		TestTrue(TEXT("Uses editor snapshot"), Live.Frames[0].bFromEditorGraph);
		TestTrue(TEXT("Graph frame remains sparse"), Live.Frames[1].Outputs.IsEmpty());
	}
	TestEqual(TEXT("Snapshot did not write back"), Definition->ComputeContentHash(), Before);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperFrameBoundsTest, "RigMapper.DefinitionLifecycle.FrameEvaluation.Bounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperFrameBoundsTest::RunTest(const FString& Parameters)
{
	URigMapperDefinition* Definition = NewObject<URigMapperDefinition>();
	Definition->Inputs.Add(TEXT("A"));
	Definition->Outputs.Add(TEXT("B"), TEXT("A"));
	TArray<FRigMapperScriptInputFrame> Frames;
	TestFalse(TEXT("No frames"), URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames).bSucceeded);
	Frames.SetNum(513);
	TestFalse(TEXT("Over frame limit"), URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames).bSucceeded);
	Frames.SetNum(512);
	TestTrue(TEXT("At frame limit"), URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames).bSucceeded);
	Frames.SetNum(2);
	Frames[0].Inputs = { { TEXT("A"), 1.0 } };
	Frames[1].Inputs = { { TEXT("A"), std::numeric_limits<double>::infinity() } };
	const FRigMapperScriptFrameBatchResult Invalid = URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames);
	TestFalse(TEXT("Non-finite input fails"), Invalid.bSucceeded);
	TestTrue(TEXT("Identifies bad frame"), Invalid.Status.Contains(TEXT("Frame 1")));
	TestTrue(TEXT("No partial output"), Invalid.Frames.IsEmpty());
	Frames[1].Inputs.Reset();
	Frames[1].Inputs.SetNum(131072);
	TestFalse(TEXT("Cumulative sample limit"), URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames).bSucceeded);
	Frames.Reset();
	Frames.SetNum(512);
	for (int32 Index = 0; Index < 256; ++Index)
	{
		Definition->Outputs.Add(FString::Printf(TEXT("Extra%d"), Index), TEXT("A"));
	}
	const FRigMapperScriptFrameBatchResult TooWide = URigMapperDefinitionService::EvaluateDefinitionFrames(Definition, Frames);
	TestFalse(TEXT("Output limit"), TooWide.bSucceeded);
	TestTrue(TEXT("Output limit diagnostic"), TooWide.Status.Contains(TEXT("potential output")));
	return true;
}

#endif
