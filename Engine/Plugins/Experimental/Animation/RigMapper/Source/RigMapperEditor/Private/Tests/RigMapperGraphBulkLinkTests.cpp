// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Misc/ScopeExit.h"
#include "RigMapperDefinition.h"
#include "RigMapperDefinitionService.h"
#include "RigMapperEditorGraphUtils.h"
#include "RigMapperGraph/RigMapperDefinitionEditorGraph.h"
#include "RigMapperGraph/RigMapperDefinitionEditorGraphNode.h"
#include "RigMapperGraph/RigMapperGraphEditService.h"
#include "RigMapperGraphScriptTypes.h"
#include "RigMapperGraphService.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RigMapper::EditorGraph::Tests::BulkLink
{
	static URigMapperDefinition* MakeEmptyDefinition()
	{
		return NewObject<URigMapperDefinition>((UObject*)GetTransientPackage(), NAME_None, RF_Transactional);
	}

	static FRigMapperScriptBulkMappingItem MakeDirect(const FString& InSource, const FString& InOutput, bool bReplace = false)
	{
		FRigMapperScriptBulkMappingItem Item;
		Item.Kind = ERigMapperScriptBulkMappingKind::DirectLink;
		Item.SourceName = InSource;
		Item.OutputName = InOutput;
		Item.bReplaceExisting = bReplace;
		return Item;
	}

	static FRigMapperScriptBulkMappingItem MakeWeightedSum(const FString& InFeature, const FString& InOutput,
		const TArray<FRigMapperScriptWeightedInput>& InInputs, bool bSetRange = false,
		const FRigMapperFeatureRange& InRange = FRigMapperFeatureRange(), bool bReplace = false)
	{
		FRigMapperScriptBulkMappingItem Item;
		Item.Kind = ERigMapperScriptBulkMappingKind::WeightedSum;
		Item.FeatureName = InFeature;
		Item.OutputName = InOutput;
		Item.WeightedInputs = InInputs;
		Item.bSetRange = bSetRange;
		Item.Range = InRange;
		Item.bReplaceExisting = bReplace;
		return Item;
	}

	static FRigMapperScriptBulkMappingItem MakeSdk(const FString& InFeature, const FString& InSource, const FString& InOutput,
		const TArray<FRigMapperSdkKey>& InKeys, bool bReplace = false)
	{
		FRigMapperScriptBulkMappingItem Item;
		Item.Kind = ERigMapperScriptBulkMappingKind::SDK;
		Item.FeatureName = InFeature;
		Item.SourceName = InSource;
		Item.OutputName = InOutput;
		Item.SdkKeys = InKeys;
		Item.bReplaceExisting = bReplace;
		return Item;
	}

	static double FindSampleValue(const FRigMapperScriptEvaluateResult& InEval, const TCHAR* InName)
	{
		for (const FRigMapperScriptSample& Sample : InEval.Outputs)
		{
			if (Sample.Name.Equals(InName, ESearchCase::CaseSensitive))
			{
				return Sample.Value;
			}
		}
		return -9999.0;
	}

	static uint32 ComputeGraphContentHash(URigMapperDefinition* InDefinition)
	{
		URigMapperDefinitionEditorGraph* Graph = UE::RigMapper::EditorGraph::FindInitializedGraph(InDefinition);
		if (!Graph)
		{
			return InDefinition->ComputeContentHash();
		}
		URigMapperDefinition* Scratch = NewObject<URigMapperDefinition>((UObject*)GetTransientPackage(), NAME_None, RF_Transient);
		Graph->ApplyToDefinition(Scratch);
		return Scratch->ComputeContentHash();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperGraphBulkLinkCreateAndEvaluateTest,
	"RigMapper.GraphEdit.BulkLink.CreateAndEvaluate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperGraphBulkLinkCreateAndEvaluateTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BulkLink;

	UTransactor* PreviousTrans = GEditor ? GEditor->Trans.Get() : nullptr;
	TStrongObjectPtr<UTransBuffer> PrivateUndo(NewObject<UTransBuffer>());
	PrivateUndo->Initialize(4 * 1024 * 1024);
	if (GEditor)
	{
		GEditor->Trans = PrivateUndo.Get();
	}
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->Trans = PreviousTrans;
		}
	};

	URigMapperDefinition* Definition = MakeEmptyDefinition();

	FRigMapperFeatureRange ClampedRange;
	ClampedRange.bHasLowerBound = true;
	ClampedRange.LowerBound = 0.0;
	ClampedRange.bHasUpperBound = true;
	ClampedRange.UpperBound = 0.75;

	TArray<FRigMapperScriptBulkMappingItem> Batch;
	Batch.Add(MakeDirect(TEXT("InA"), TEXT("OutDirect")));
	Batch.Add(MakeWeightedSum(TEXT("WsBlend"), TEXT("OutBlend"),
		{ { TEXT("InA"), 0.5 }, { TEXT("InB"), 1.0 } }, true, ClampedRange));
	// Unsorted keys to verify SDK key sorting.
	Batch.Add(MakeSdk(TEXT(""), TEXT("InB"), TEXT("OutSdk"),
		{ { 1.0, 0.8 }, { 0.0, 0.0 } }));

	const FRigMapperScriptBulkMappingResult Result = URigMapperGraphService::AddMappingsBulk(Definition, Batch);
	if (!TestTrue(FString::Printf(TEXT("Bulk creation succeeded: %s"), *Result.Status), Result.bSucceeded))
	{
		return false;
	}
	TestEqual(TEXT("Three item results"), Result.ItemResults.Num(), 3);
	TestTrue(TEXT("Auto-generated SDK feature name is non-empty"), !Result.ItemResults[2].FeatureName.IsEmpty());
	TestTrue(TEXT("Nodes were created"), Result.CreatedNodeNames.Num() >= 7);

	const FRigMapperScriptValidationReport Validation = URigMapperDefinitionService::ValidateDefinition(Definition);
	TestTrue(FString::Printf(TEXT("Resulting definition is valid: %s"), *Validation.Status), Validation.bValid);

	const FRigMapperScriptEvaluateResult Eval = URigMapperDefinitionService::EvaluateDefinition(Definition,
		{ { TEXT("InA"), 0.6 }, { TEXT("InB"), 0.5 } });
	TestTrue(TEXT("Evaluation succeeded"), Eval.bSucceeded && Eval.bValid);
	TestTrue(TEXT("OutDirect == 0.6"), FMath::IsNearlyEqual(FindSampleValue(Eval, TEXT("OutDirect")), 0.6, 1e-4));
	// 0.6 * 0.5 + 0.5 * 1.0 = 0.8, clamped to 0.75.
	TestTrue(TEXT("OutBlend == 0.75 (clamped)"), FMath::IsNearlyEqual(FindSampleValue(Eval, TEXT("OutBlend")), 0.75, 1e-4));
	// Linear interpolation of (0,0)-(1,0.8) at 0.5 = 0.4.
	TestTrue(TEXT("OutSdk == 0.4"), FMath::IsNearlyEqual(FindSampleValue(Eval, TEXT("OutSdk")), 0.4, 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperGraphBulkLinkPreflightAllOrNothingTest,
	"RigMapper.GraphEdit.BulkLink.PreflightAllOrNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperGraphBulkLinkPreflightAllOrNothingTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BulkLink;

	UTransactor* PreviousTrans = GEditor ? GEditor->Trans.Get() : nullptr;
	TStrongObjectPtr<UTransBuffer> PrivateUndo(NewObject<UTransBuffer>());
	PrivateUndo->Initialize(4 * 1024 * 1024);
	if (GEditor)
	{
		GEditor->Trans = PrivateUndo.Get();
	}
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->Trans = PreviousTrans;
		}
	};

	URigMapperDefinition* Definition = MakeEmptyDefinition();
	TestTrue(TEXT("Seed initial mapping"),
		URigMapperGraphService::AddMappingsBulk(Definition, { MakeDirect(TEXT("InA"), TEXT("OutA")) }).bSucceeded);

	const URigMapperDefinitionEditorGraph* Graph = UE::RigMapper::EditorGraph::FindInitializedGraph(Definition);
	if (!TestNotNull(TEXT("Graph exists"), Graph))
	{
		return false;
	}
	const int32 NodesBefore = Graph->Nodes.Num();
	const uint32 HashBefore = ComputeGraphContentHash(Definition);
	const int32 UndoCountBefore = PrivateUndo->GetQueueLength();

	TArray<FRigMapperScriptBulkMappingItem> BadBatch;
	BadBatch.Add(MakeDirect(TEXT("InNew"), TEXT("OutNew")));
	// Name/kind clash: InA is already an Input node.
	BadBatch.Add(MakeWeightedSum(TEXT("InA"), TEXT("OutClash"), { { TEXT("InNew"), 1.0 } }));
	// Occupied output without bReplaceExisting.
	BadBatch.Add(MakeDirect(TEXT("InNew"), TEXT("OutA"), false));
	// Invalid SDK keys (duplicate In value).
	BadBatch.Add(MakeSdk(TEXT("BadSdk"), TEXT("InNew"), TEXT("OutBadSdk"), { { 0.5, 0.0 }, { 0.5, 1.0 } }));

	const FRigMapperScriptBulkMappingResult Result = URigMapperGraphService::AddMappingsBulk(Definition, BadBatch);
	TestFalse(TEXT("Bad batch fails preflight"), Result.bSucceeded);
	TestEqual(TEXT("All 4 items reported"), Result.ItemResults.Num(), 4);
	TestTrue(TEXT("Item 0 passed preflight"), Result.ItemResults[0].bSucceeded);
	TestFalse(TEXT("Item 1 failed (kind clash)"), Result.ItemResults[1].bSucceeded);
	TestFalse(TEXT("Item 2 failed (occupied output)"), Result.ItemResults[2].bSucceeded);
	TestFalse(TEXT("Item 3 failed (duplicate SDK key)"), Result.ItemResults[3].bSucceeded);

	TestEqual(TEXT("Node count unchanged"), Graph->Nodes.Num(), NodesBefore);
	TestEqual(TEXT("Compiled content hash unchanged"), ComputeGraphContentHash(Definition), HashBefore);
	TestEqual(TEXT("No undo transaction recorded"), PrivateUndo->GetQueueLength(), UndoCountBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperGraphBulkLinkCyclesAndReplaceTest,
	"RigMapper.GraphEdit.BulkLink.CyclesAndReplaceExisting",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperGraphBulkLinkCyclesAndReplaceTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BulkLink;

	UTransactor* PreviousTrans = GEditor ? GEditor->Trans.Get() : nullptr;
	TStrongObjectPtr<UTransBuffer> PrivateUndo(NewObject<UTransBuffer>());
	PrivateUndo->Initialize(4 * 1024 * 1024);
	if (GEditor)
	{
		GEditor->Trans = PrivateUndo.Get();
	}
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->Trans = PreviousTrans;
		}
	};

	URigMapperDefinition* Definition = MakeEmptyDefinition();

	// Inter-item cycle: F1 takes F2, F2 takes F1.
	TArray<FRigMapperScriptBulkMappingItem> CycleBatch;
	CycleBatch.Add(MakeWeightedSum(TEXT("F1"), TEXT("Out1"), { { TEXT("F2"), 1.0 } }));
	CycleBatch.Add(MakeWeightedSum(TEXT("F2"), TEXT("Out2"), { { TEXT("F1"), 1.0 } }));
	const FRigMapperScriptBulkMappingResult CycleResult = URigMapperGraphService::AddMappingsBulk(Definition, CycleBatch);
	TestFalse(TEXT("Inter-item cycle rejected"), CycleResult.bSucceeded);

	FRigMapperScriptBulkMappingItem Sdk = MakeSdk(TEXT("SharedSdk"), TEXT("InOld"), TEXT("SdkOut"), { { 0.0, 0.0 }, { 1.0, 1.0 } });
	TestTrue(TEXT("Seed shared SDK"), URigMapperGraphService::AddMappingsBulk(Definition,
		{ Sdk, MakeDirect(TEXT("SharedSdk"), TEXT("OtherOut")) }).bSucceeded);
	const uint32 BeforeReplace = ComputeGraphContentHash(Definition);
	Sdk.SdkKeys[1].Out = 0.5;
	TestFalse(TEXT("Same driver cannot silently replace keys"), URigMapperGraphService::AddMappingsBulk(Definition, { Sdk }).bSucceeded);
	TestEqual(TEXT("Shared SDK unchanged"), ComputeGraphContentHash(Definition), BeforeReplace);
	Sdk.bReplaceExisting = true;
	TestTrue(TEXT("Explicit SDK replacement succeeds"), URigMapperGraphService::AddMappingsBulk(Definition, { Sdk }).bSucceeded);
	const FRigMapperScriptEvaluateResult SharedEval = URigMapperDefinitionService::EvaluateDefinition(Definition, { { TEXT("InOld"), 1.0 } });
	TestTrue(TEXT("Shared output follows new keys"), FMath::IsNearlyEqual(FindSampleValue(SharedEval, TEXT("OtherOut")), 0.5, 1e-4));

	// Seed valid mapping, then replace with bReplaceExisting = true.
	TestTrue(TEXT("Seed mapping"),
		URigMapperGraphService::AddMappingsBulk(Definition, { MakeDirect(TEXT("InOld"), TEXT("OutShared")) }).bSucceeded);

	const FRigMapperScriptBulkMappingResult ReplaceResult = URigMapperGraphService::AddMappingsBulk(
		Definition, { MakeDirect(TEXT("InNew"), TEXT("OutShared"), true) });
	TestTrue(FString::Printf(TEXT("Replace succeeded: %s"), *ReplaceResult.Status), ReplaceResult.bSucceeded);

	const FRigMapperScriptEvaluateResult Eval = URigMapperDefinitionService::EvaluateDefinition(Definition,
		{ { TEXT("InOld"), 0.2 }, { TEXT("InNew"), 0.9 } });
	TestTrue(TEXT("Replaced output follows InNew"), FMath::IsNearlyEqual(FindSampleValue(Eval, TEXT("OutShared")), 0.9, 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperGraphBulkLinkUndoRedoTest,
	"RigMapper.GraphEdit.BulkLink.UndoRedoSingleTransaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperGraphBulkLinkUndoRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BulkLink;

	UTransactor* PreviousTrans = GEditor ? GEditor->Trans.Get() : nullptr;
	TStrongObjectPtr<UTransBuffer> PrivateUndo(NewObject<UTransBuffer>());
	PrivateUndo->Initialize(4 * 1024 * 1024);
	if (GEditor)
	{
		GEditor->Trans = PrivateUndo.Get();
	}
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->Trans = PreviousTrans;
		}
	};

	URigMapperDefinition* Definition = MakeEmptyDefinition();
	// Initialize the graph before measuring so graph creation isn't conflated with the bulk edit.
	URigMapperDefinitionEditorGraph* Graph = UE::RigMapper::EditorGraph::GetOrCreateInitializedGraph(Definition, false);
	if (!TestNotNull(TEXT("Graph initialized"), Graph))
	{
		return false;
	}
	const int32 NodesInitial = Graph->Nodes.Num();
	const int32 UndoInitial = PrivateUndo->GetQueueLength();

	TArray<FRigMapperScriptBulkMappingItem> Batch;
	Batch.Add(MakeDirect(TEXT("In1"), TEXT("Out1")));
	Batch.Add(MakeDirect(TEXT("In2"), TEXT("Out2")));
	Batch.Add(MakeWeightedSum(TEXT("Ws1"), TEXT("OutWs"), { { TEXT("In1"), 0.5 }, { TEXT("In2"), 0.5 } }));
	Batch.Add(MakeSdk(TEXT("Sdk1"), TEXT("In1"), TEXT("OutSdk"), { { 0.0, 0.0 }, { 1.0, 1.0 } }));

	const FRigMapperScriptBulkMappingResult Result = URigMapperGraphService::AddMappingsBulk(Definition, Batch);
	if (!TestTrue(FString::Printf(TEXT("Bulk apply succeeded: %s"), *Result.Status), Result.bSucceeded))
	{
		return false;
	}
	TestEqual(TEXT("Exactly one undo transaction recorded"), PrivateUndo->GetQueueLength(), UndoInitial + 1);
	const uint32 HashAfterApply = ComputeGraphContentHash(Definition);
	const int32 NodesAfterApply = Graph->Nodes.Num();

	if (GEditor)
	{
		GEditor->UndoTransaction();
		TestEqual(TEXT("Single undo removes all bulk-created nodes"), Graph->Nodes.Num(), NodesInitial);

		GEditor->RedoTransaction();
		TestEqual(TEXT("Single redo restores all bulk-created nodes"), Graph->Nodes.Num(), NodesAfterApply);
		TestEqual(TEXT("Single redo restores exact compiled content"), ComputeGraphContentHash(Definition), HashAfterApply);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperGraphBulkLinkSyncConflictAndCapTest,
	"RigMapper.GraphEdit.BulkLink.SyncConflictAndBatchCap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperGraphBulkLinkSyncConflictAndCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BulkLink;

	URigMapperDefinition* Definition = MakeEmptyDefinition();

	// Empty batch rejected.
	const FRigMapperScriptBulkMappingResult EmptyResult = URigMapperGraphService::AddMappingsBulk(Definition, {});
	TestFalse(TEXT("Empty batch rejected"), EmptyResult.bSucceeded);

	// Batch larger than cap rejected.
	TArray<FRigMapperScriptBulkMappingItem> Oversized;
	Oversized.Reserve(FRigMapperGraphEditService::MaxBulkMappingBatchSize + 1);
	for (int32 Index = 0; Index < FRigMapperGraphEditService::MaxBulkMappingBatchSize + 1; ++Index)
	{
		Oversized.Add(MakeDirect(FString::Printf(TEXT("In_%d"), Index), FString::Printf(TEXT("Out_%d"), Index)));
	}
	const FRigMapperScriptBulkMappingResult CapResult = URigMapperGraphService::AddMappingsBulk(Definition, Oversized);
	TestFalse(TEXT("Oversized batch rejected"), CapResult.bSucceeded);

	// Sync conflict refusal: unapplied graph edit + external definition mutation.
	TestTrue(TEXT("Create unapplied graph edit"),
		URigMapperGraphService::AddMappingsBulk(Definition, { MakeDirect(TEXT("InA"), TEXT("OutA")) }).bSucceeded);
	Definition->Inputs.Add(TEXT("ExternalInput"));
	Definition->Outputs.Add(TEXT("ExternalOutput"), TEXT("ExternalInput"));
	AddExpectedMessagePlain(TEXT("changed outside the graph while the graph has unapplied edits"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 1);
	Definition->BroadcastDefinitionModified();

	const URigMapperDefinitionEditorGraph* Graph = UE::RigMapper::EditorGraph::FindInitializedGraph(Definition);
	if (TestNotNull(TEXT("Graph present"), Graph))
	{
		TestTrue(TEXT("Graph reports sync conflict"), Graph->HasSyncConflictWithDefinition());
	}
	const FRigMapperScriptBulkMappingResult ConflictResult = URigMapperGraphService::AddMappingsBulk(
		Definition, { MakeDirect(TEXT("InB"), TEXT("OutB")) });
	TestFalse(TEXT("Bulk edit refused under sync conflict"), ConflictResult.bSucceeded);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
