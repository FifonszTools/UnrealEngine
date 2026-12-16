// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "IAssetTools.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#include "RigMapperAssetScriptTypes.h"
#include "RigMapperAssetService.h"
#include "RigMapperDefinition.h"
#include "RigMapperDefinitionService.h"
#include "RigMapperEditorGraphUtils.h"
#include "RigMapperGraph/RigMapperDefinitionEditorGraph.h"
#include "RigMapperGraphScriptTypes.h"
#include "RigMapperGraphService.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::RigMapper::EditorGraph::Tests::BakeService
{
	static URigMapperDefinition* CreateDefinitionAsset(const FString& InAssetPath)
	{
		const FRigMapperScriptAssetInfo Created = URigMapperAssetService::CreateDefinition(InAssetPath, false, false);
		return Created.bSucceeded ? Created.Definition.Get() : nullptr;
	}

	static void ValidateDefinition(URigMapperDefinition* InDefinition)
	{
		FRigMapperValidationContext Context;
		InDefinition->Validate(&Context);
	}

	static void CleanupDefinitions(const TArray<URigMapperDefinition*>& InDefinitions)
	{
		for (URigMapperDefinition* Definition : InDefinitions)
		{
			if (Definition)
			{
				URigMapperAssetService::DeleteDefinition(Definition, true, true);
			}
		}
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
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperBakeDefinitionsTwoAndThreeLayersTest,
	"RigMapper.AssetLifecycle.BakeDefinitions.TwoAndThreeLayers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperBakeDefinitionsTwoAndThreeLayersTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BakeService;

	const FString Folder = FString::Printf(TEXT("/Temp/__RigMapperBakeTests_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	TArray<URigMapperDefinition*> CreatedDefs;
	ON_SCOPE_EXIT
	{
		CleanupDefinitions(CreatedDefs);
	};

	URigMapperDefinition* DefA = CreateDefinitionAsset(Folder + TEXT("/RM_A"));
	URigMapperDefinition* DefB = CreateDefinitionAsset(Folder + TEXT("/RM_B"));
	URigMapperDefinition* DefC = CreateDefinitionAsset(Folder + TEXT("/RM_C"));
	if (!TestNotNull(TEXT("DefA created"), DefA) || !TestNotNull(TEXT("DefB created"), DefB) || !TestNotNull(TEXT("DefC created"), DefC))
	{
		return false;
	}
	CreatedDefs.Add(DefA);
	CreatedDefs.Add(DefB);
	CreatedDefs.Add(DefC);

	// Layer A: InA -> ws_a (0.5) -> Mid1; InB -> Mid2.
	DefA->Inputs = { TEXT("InA"), TEXT("InB") };
	{
		FRigMapperWsFeature& Ws = DefA->Features.WeightedSums.AddDefaulted_GetRef();
		Ws.Name = TEXT("ws_a");
		Ws.Inputs.Add(TEXT("InA"), 0.5);
	}
	DefA->Outputs.Add(TEXT("Mid1"), TEXT("ws_a"));
	DefA->Outputs.Add(TEXT("Mid2"), TEXT("InB"));
	ValidateDefinition(DefA);

	// Layer B: Mid1 -> sdk_b ((0,0)-(1,0.8)) -> Mid3; Mid2 -> ws_b (0.4) -> Mid4.
	DefB->Inputs = { TEXT("Mid1"), TEXT("Mid2") };
	{
		FRigMapperSdkFeature& Sdk = DefB->Features.SDKs.AddDefaulted_GetRef();
		Sdk.Name = TEXT("sdk_b");
		Sdk.Input = TEXT("Mid1");
		Sdk.Keys = { { 0.0, 0.0 }, { 1.0, 0.8 } };

		FRigMapperWsFeature& Ws = DefB->Features.WeightedSums.AddDefaulted_GetRef();
		Ws.Name = TEXT("ws_b");
		Ws.Inputs.Add(TEXT("Mid2"), 0.4);
	}
	DefB->Outputs.Add(TEXT("Mid3"), TEXT("sdk_b"));
	DefB->Outputs.Add(TEXT("Mid4"), TEXT("ws_b"));
	ValidateDefinition(DefB);

	// Layer C: Mid3 (1.0) + Mid4 (0.5) -> ws_c -> OutFinal.
	DefC->Inputs = { TEXT("Mid3"), TEXT("Mid4") };
	{
		FRigMapperWsFeature& Ws = DefC->Features.WeightedSums.AddDefaulted_GetRef();
		Ws.Name = TEXT("ws_c");
		Ws.Inputs.Add(TEXT("Mid3"), 1.0);
		Ws.Inputs.Add(TEXT("Mid4"), 0.5);
	}
	DefC->Outputs.Add(TEXT("OutFinal"), TEXT("ws_c"));
	ValidateDefinition(DefC);

	const FString DestPath = Folder + TEXT("/RM_Baked");
	const FRigMapperScriptBakeResult Bake2 = URigMapperAssetService::BakeDefinitions({ DefA->GetPathName(), DefB->GetPathName() }, DestPath);
	if (!TestTrue(FString::Printf(TEXT("2-layer bake succeeded: %s"), *Bake2.Status), Bake2.bSucceeded)
		|| !TestNotNull(TEXT("Baked definition returned"), Bake2.Definition.Get()))
	{
		return false;
	}
	CreatedDefs.Add(Bake2.Definition);
	TestTrue(TEXT("Created new asset"), Bake2.bCreatedNewAsset);
	TestEqual(TEXT("2-layer output count"), Bake2.OutputCount, 2);
	TestTrue(TEXT("2-layer has inputs"), Bake2.InputCount >= 2);
	TestTrue(TEXT("2-layer has features"), Bake2.FeatureCount >= 2);
	TestEqual(TEXT("No errors"), Bake2.Errors.Num(), 0);

	// Compare 2-layer baked evaluation to chained EvaluateDefinition.
	const TArray<FRigMapperScriptSample> Samples = { { TEXT("InA"), 0.8 }, { TEXT("InB"), 0.5 } };
	const FRigMapperScriptEvaluateResult Step1 = URigMapperDefinitionService::EvaluateDefinition(DefA, Samples);
	const FRigMapperScriptEvaluateResult Step2 = URigMapperDefinitionService::EvaluateDefinition(DefB, Step1.Outputs);
	const FRigMapperScriptEvaluateResult Eval2 = URigMapperDefinitionService::EvaluateDefinition(Bake2.Definition, Samples);
	TestTrue(TEXT("Mid3 matches chained evaluation"),
		FMath::IsNearlyEqual(FindSampleValue(Eval2, TEXT("Mid3")), FindSampleValue(Step2, TEXT("Mid3")), 1e-4));
	TestTrue(TEXT("Mid4 matches chained evaluation"),
		FMath::IsNearlyEqual(FindSampleValue(Eval2, TEXT("Mid4")), FindSampleValue(Step2, TEXT("Mid4")), 1e-4));

	// Initialize the destination's editor graph, then update the existing destination with a 3-layer bake.
	URigMapperDefinitionEditorGraph* DestGraph = UE::RigMapper::EditorGraph::GetOrCreateInitializedGraph(Bake2.Definition, false);
	if (!TestNotNull(TEXT("Destination editor graph initialized"), DestGraph))
	{
		return false;
	}

	const FRigMapperScriptBakeResult Bake3 = URigMapperAssetService::BakeDefinitions(
		{ DefA->GetPathName(), DefB->GetPathName(), DefC->GetPathName() }, DestPath);
	if (!TestTrue(FString::Printf(TEXT("3-layer bake into existing asset succeeded: %s"), *Bake3.Status), Bake3.bSucceeded))
	{
		return false;
	}
	TestFalse(TEXT("Updated existing asset (not newly created)"), Bake3.bCreatedNewAsset);
	TestEqual(TEXT("Same destination object updated"), Bake3.Definition.Get(), Bake2.Definition.Get());
	TestEqual(TEXT("3-layer output count"), Bake3.OutputCount, 1);
	TestFalse(TEXT("Editor graph synced cleanly (not out of sync)"), DestGraph->IsDefinitionOutOfSync());
	TestFalse(TEXT("Editor graph has no sync conflict"), DestGraph->HasSyncConflictWithDefinition());
	TestNotNull(TEXT("Editor graph now contains OutFinal"), DestGraph->FindOutputNodeByName(TEXT("OutFinal")));

	const FRigMapperScriptEvaluateResult Step3 = URigMapperDefinitionService::EvaluateDefinition(DefC, Step2.Outputs);
	const FRigMapperScriptEvaluateResult Eval3 = URigMapperDefinitionService::EvaluateDefinition(Bake3.Definition, Samples);
	TestTrue(TEXT("OutFinal matches 3-layer chained evaluation"),
		FMath::IsNearlyEqual(FindSampleValue(Eval3, TEXT("OutFinal")), FindSampleValue(Step3, TEXT("OutFinal")), 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperBakeDefinitionsWarningsAndFailuresTest,
	"RigMapper.AssetLifecycle.BakeDefinitions.WarningsAndFailures",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperBakeDefinitionsWarningsAndFailuresTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BakeService;

	const FString Folder = FString::Printf(TEXT("/Temp/__RigMapperBakeWarnTests_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	TArray<URigMapperDefinition*> CreatedDefs;
	ON_SCOPE_EXIT
	{
		CleanupDefinitions(CreatedDefs);
	};

	URigMapperDefinition* Def1 = CreateDefinitionAsset(Folder + TEXT("/RM_1"));
	URigMapperDefinition* Def2 = CreateDefinitionAsset(Folder + TEXT("/RM_2"));
	if (!TestNotNull(TEXT("Def1 created"), Def1) || !TestNotNull(TEXT("Def2 created"), Def2))
	{
		return false;
	}
	CreatedDefs.Add(Def1);
	CreatedDefs.Add(Def2);

	Def1->Inputs = { TEXT("InA") };
	Def1->Outputs.Add(TEXT("Mid1"), TEXT("InA"));
	ValidateDefinition(Def1);

	Def2->Inputs = { TEXT("Mid1"), TEXT("MidUnmatched") };
	Def2->Outputs.Add(TEXT("OutMatched"), TEXT("Mid1"));
	Def2->Outputs.Add(TEXT("OutDropped"), TEXT("MidUnmatched"));
	ValidateDefinition(Def2);

	// Unmatched layer term produces warning(s) while succeeding.
	const FString WarnDestPath = Folder + TEXT("/RM_WarnBaked");
	const FRigMapperScriptBakeResult WarnResult = URigMapperAssetService::BakeDefinitions(
		{ Folder + TEXT("/RM_1"), Def2->GetPathName() }, WarnDestPath);
	if (TestTrue(FString::Printf(TEXT("Bake with unmatched term succeeded: %s"), *WarnResult.Status), WarnResult.bSucceeded))
	{
		CreatedDefs.Add(WarnResult.Definition);
		TestTrue(TEXT("Unmatched term warning reported"), WarnResult.Warnings.Num() > 0);
	}

	// Fewer than 2 inputs fails and creates nothing.
	const FString NeverCreatedPath = Folder + TEXT("/RM_NeverCreated");
	const FRigMapperScriptBakeResult TooFew = URigMapperAssetService::BakeDefinitions({ Def1->GetPathName() }, NeverCreatedPath);
	TestFalse(TEXT("Single input rejected"), TooFew.bSucceeded);
	TestNull(TEXT("Failed bake did not create package"), FindPackage(nullptr, *NeverCreatedPath));

	// Missing input fails and creates nothing.
	const FRigMapperScriptBakeResult MissingInput = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Folder + TEXT("/RM_DoesNotExist") }, NeverCreatedPath);
	TestFalse(TEXT("Missing input rejected"), MissingInput.bSucceeded);
	TestNull(TEXT("Missing input did not create package"), FindPackage(nullptr, *NeverCreatedPath));

	const FRigMapperScriptBakeResult WrongObject = URigMapperAssetService::BakeDefinitions(
		{ Folder + TEXT("/RM_1.WrongObject"), Def2->GetPathName() }, NeverCreatedPath);
	TestFalse(TEXT("Explicit object cannot fall back to main asset"), WrongObject.bSucceeded);
	TestNull(TEXT("Wrong object did not create package"), FindPackage(nullptr, *NeverCreatedPath));

	// Destination equal to one of the inputs is refused without mutating it.
	const uint32 Def1HashBefore = Def1->ComputeContentHash();
	const FRigMapperScriptBakeResult SelfDest = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, Def1->GetPathName());
	TestFalse(TEXT("Destination matching an input is rejected"), SelfDest.bSucceeded);
	TestEqual(TEXT("Input definition untouched"), Def1->ComputeContentHash(), Def1HashBefore);

	// Non-writable engine root is refused.
	const FRigMapperScriptBakeResult EngineRoot = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, TEXT("/Engine/RigMapperBakeForbidden"));
	TestFalse(TEXT("Engine root destination rejected"), EngineRoot.bSucceeded);

	// Destination with unapplied editor graph edits is refused.
	if (WarnResult.Definition)
	{
		FRigMapperScriptNodeSpec ExtraNode;
		ExtraNode.NodeType = ERigMapperFeatureType::Input;
		ExtraNode.Name = TEXT("UnappliedInput");
		TestTrue(TEXT("Add unapplied graph edit to destination"),
			URigMapperGraphService::AddNode(WarnResult.Definition, ExtraNode).bSucceeded);
		const FRigMapperScriptBakeResult UnappliedRefusal = URigMapperAssetService::BakeDefinitions(
			{ Def1->GetPathName(), Def2->GetPathName() }, WarnDestPath);
		TestFalse(TEXT("Destination with unapplied graph edits rejected"), UnappliedRefusal.bSucceeded);
	}

	FRigMapperScriptNodeSpec SourceEdit;
	SourceEdit.NodeType = ERigMapperFeatureType::Input;
	SourceEdit.Name = TEXT("PendingSourceInput");
	TestTrue(TEXT("Edit second source graph"), URigMapperGraphService::AddNode(Def2, SourceEdit).bSucceeded);
	const FRigMapperScriptBakeResult DirtySource = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, NeverCreatedPath);
	TestFalse(TEXT("Unapplied source edits rejected"), DirtySource.bSucceeded);
	TestTrue(TEXT("Error identifies source"), DirtySource.Status.Contains(Def2->GetPathName()));
	TestNull(TEXT("Dirty source did not create package"), FindPackage(nullptr, *NeverCreatedPath));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRigMapperBakeDefinitionsAssetPermissionsTest,
	"RigMapper.AssetLifecycle.BakeDefinitions.AssetPermissions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperBakeDefinitionsAssetPermissionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::EditorGraph::Tests::BakeService;

	const FString GuidStr = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString SourceFolder = FString::Printf(TEXT("/Game/__RigMapperBakePermSrc_%s"), *GuidStr);
	const FString DestFolder = FString::Printf(TEXT("/Game/__RigMapperBakePermDst_%s"), *GuidStr);
	const FName PermissionOwner(*FString::Printf(TEXT("RigMapperBakePermTest_%s"), *GuidStr));

	TArray<URigMapperDefinition*> CreatedDefs;
	ON_SCOPE_EXIT
	{
		IAssetTools::Get().GetFolderPermissionList()->UnregisterOwner(PermissionOwner);
		IAssetTools::Get().GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
		CleanupDefinitions(CreatedDefs);
	};

	URigMapperDefinition* Def1 = CreateDefinitionAsset(SourceFolder + TEXT("/RM_1"));
	URigMapperDefinition* Def2 = CreateDefinitionAsset(SourceFolder + TEXT("/RM_2"));
	URigMapperDefinition* ExistingDst = CreateDefinitionAsset(DestFolder + TEXT("/RM_Existing"));
	if (!TestNotNull(TEXT("Def1 created"), Def1) || !TestNotNull(TEXT("Def2 created"), Def2) || !TestNotNull(TEXT("ExistingDst created"), ExistingDst))
	{
		return false;
	}
	CreatedDefs.Add(Def1);
	CreatedDefs.Add(Def2);
	CreatedDefs.Add(ExistingDst);

	for (URigMapperDefinition* Def : { Def1, Def2, ExistingDst })
	{
		Def->Inputs = { TEXT("InA") };
		Def->Outputs.Add(TEXT("OutA"), TEXT("InA"));
		ValidateDefinition(Def);
	}

	// Make DestFolder read-only: both creating a new destination and updating an existing one must be refused.
	IAssetTools::Get().GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, FStringView(DestFolder));

	const FString NewDstPath = DestFolder + TEXT("/RM_New");
	const FRigMapperScriptBakeResult CreateRefused = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, NewDstPath);
	TestFalse(TEXT("Creating in read-only folder refused"), CreateRefused.bSucceeded);
	TestNull(TEXT("Refused creation left no package"), FindPackage(nullptr, *NewDstPath));

	const FRigMapperScriptBakeResult UpdateRefused = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, ExistingDst->GetPathName());
	TestFalse(TEXT("Updating in read-only folder refused"), UpdateRefused.bSucceeded);

	// Hide SourceFolder: baking from hidden inputs must be refused.
	IAssetTools::Get().GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
	IAssetTools::Get().GetFolderPermissionList()->AddDenyListItem(PermissionOwner, FStringView(SourceFolder));

	const FRigMapperScriptBakeResult HiddenInputRefused = URigMapperAssetService::BakeDefinitions(
		{ Def1->GetPathName(), Def2->GetPathName() }, NewDstPath);
	TestFalse(TEXT("Hidden source definition refused"), HiddenInputRefused.bSucceeded);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
