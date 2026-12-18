// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComputeFramework/ComputeGraph.h"
#include "Misc/AutomationTest.h"
#include "OptimusDeformerInstance.h"
#include "OptimusSkinnedMeshTrackingExtension.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshTrackingReadableOutputsTest, "System.Plugins.DeformerGraph.SkinnedMeshTracking.ReadableOutputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshTrackingReadableOutputsTest::RunTest(const FString& Parameters)
{
	using FRecordedOutputs = FOptimusSkinnedMeshTrackingExtension::FRecordedOutputs;
	constexpr EMeshDeformerOutputBuffer Position = EMeshDeformerOutputBuffer::SkinnedMeshPosition;
	constexpr EMeshDeformerOutputBuffer Color = EMeshDeformerOutputBuffer::SkinnedMeshVertexColor;

	const UComputeGraph* GraphA = NewObject<UComputeGraph>();
	const UComputeGraph* GraphB = NewObject<UComputeGraph>();

	{
		FRecordedOutputs Outputs;
		Outputs.Record(Position, { .Graph = GraphA, .Serial = 1 });
		TestTrue(TEXT("A repeated enqueue doesn't read its own earlier output"), Outputs.GetReadableBuffers({ .Graph = GraphA, .Serial = 2 }) == EMeshDeformerOutputBuffer::None);
		TestTrue(TEXT("A later kernel of the same enqueue reads the output"), Outputs.GetReadableBuffers({ .Graph = GraphA, .Serial = 1 }) == Position);
		TestTrue(TEXT("Another graph reads the output, even before the writer repeats"), Outputs.GetReadableBuffers({ .Graph = GraphB, .Serial = 2 }) == Position);
	}

	{
		FRecordedOutputs Outputs;
		Outputs.Record(Position | Color, { .Graph = GraphA, .Serial = 1 });
		Outputs.Record(Position, { .Graph = GraphB, .Serial = 2 });
		TestTrue(TEXT("A repeat reads what another graph wrote over its output"), Outputs.GetReadableBuffers({ .Graph = GraphA, .Serial = 3 }) == Position);
		TestTrue(TEXT("A repeat skips only the buffers its own graph wrote last"), Outputs.GetReadableBuffers({ .Graph = GraphB, .Serial = 3 }) == Color);
	}

	{
		// Two instances of one deformer run the same graph.
		const UOptimusDeformerInstance* FirstInstance = NewObject<UOptimusDeformerInstance>();
		const UOptimusDeformerInstance* SecondInstance = NewObject<UOptimusDeformerInstance>();
		FRecordedOutputs Outputs;
		Outputs.Record(Position, { .Graph = GraphA, .Serial = 1, .Instance = FirstInstance });
		TestTrue(TEXT("A second instance of the same graph reads the first instance's output"), Outputs.GetReadableBuffers({ .Graph = GraphA, .Serial = 2, .Instance = SecondInstance }) == Position);
		TestTrue(TEXT("The first instance repeating doesn't read its own earlier output"), Outputs.GetReadableBuffers({ .Graph = GraphA, .Serial = 3, .Instance = FirstInstance }) == EMeshDeformerOutputBuffer::None);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
