// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Animation/AnimBlueprint.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimSequence.h"
#include "Animation/SkeletalMeshActor.h"
#include "Animation/Skeleton.h"
#include "AssetToolsModule.h"
#include "CQTest.h"
#include "Chooser.h"
#include "ChooserAnimCaseHelpers.h"
#include "ChooserAnimTestUtils.h"
#include "ChooserTableEditorLibrary.h"
#include "Components/SkeletalMeshComponent.h"
#include "EdGraphSchema_K2.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Factories/BlueprintFactory.h"
#include "GameFramework/Character.h"
#include "IAssetTools.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/ScopeExit.h"
#include "PlayingWorldSpawner.h"

using namespace UE::ChooserCQTests;
using FLib = UChooserTableEditorLibrary;

// Editor context: the cases author Chooser Tables and Blueprints with editor factories, then evaluate them in a game world.
TEST_CLASS_WITH_FLAGS_AND_TAGS(ChooserPlayer, "Animation.Chooser", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter, "[Animation][Chooser]")
{
	FPlayingWorldSpawner Spawner;

	BEFORE_EACH()
	{
		ASSERT_THAT(IsTrue(Spawner.GetWorld().HasBegunPlay(), TEXT("Test world began play")));
	}

	/**
	 * UE-TC-10746: Chooser Player within the Animation Blueprint and Character Blueprint can evaluate a Chooser.
	 * Chooser Table (Animation Chooser) with one MF_Idle row + a Bool column set to Any; AnimBP with a Chooser Player node
	 * (Evaluate Chooser) connected to the Output Pose; Character BP using SK_Mannequin with that AnimBP as Anim Class.
	 * Expected: MF_Idle plays for the AnimBP and for the Character BP.
	 */
	TEST_METHOD_WITH_TAGS(PlayerEvaluatesChooserInAnimBPAndCharacterBP, "[UE-TC-10746]")
	{
		UWorld& World = Spawner.GetWorld();
		FCaseContent Content;
		ASSERT_THAT(IsTrue(LoadCaseContent(*TestRunner, Content), TEXT("Case content loads")));

		const FString Folder = MakeScratchFolder(TEXT("TC10746"));
		TArray<UObject*> CreatedAssets;
		ON_SCOPE_EXIT
		{
			DeleteAssets(CreatedAssets); // Postcondition: delete the newly created assets
		};

		// Chooser Table, Animation Chooser type
		UChooserTable* Chooser = CreateAnimationChooserAsset(Folder, TEXT("CT_TC10746"));
		ASSERT_THAT(IsNotNull(Chooser, TEXT("Chooser Table asset created")));
		CreatedAssets.Add(Chooser);

		// Create a row with an Asset result = MF_Idle
		TestRunner->TestEqual(TEXT("AddRow(Asset)"), FLib::AddRow(Chooser, TEXT("AssetChooser")), 0);
		TestRunner->TestTrue(TEXT("Row asset set to MF_Idle"), FLib::SetRowResultProperty(Chooser, 0, TEXT("Asset"), Content.Idle->GetPathName()));

		// Animation Blueprint for SK_Mannequin with a Chooser Player (Evaluate Chooser) connected to the Output Pose
		UAnimBlueprint* AnimBP = CreateAnimBlueprintAsset(Folder, TEXT("ABP_TC10746"), Content.Skeleton, Content.Mesh);
		ASSERT_THAT(IsNotNull(AnimBP, TEXT("Animation Blueprint asset created")));
		CreatedAssets.Add(AnimBP);
		// A public Bool variable (false) for the Bool column to read: an unbound column passes every row through without
		// reading its cells, so only a bound column evaluates the Any cell (false matches Any, not True).
		const FName BoolVarName(TEXT("ChooserBool"));
		FEdGraphPinType BoolType;
		BoolType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
		ASSERT_THAT(IsTrue(FBlueprintEditorUtils::AddMemberVariable(AnimBP, BoolVarName, BoolType, TEXT("false")), TEXT("Bool variable added to the AnimBP")));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(AnimBP, BoolVarName, false); // public (eye icon)
		ASSERT_THAT(IsTrue(AddChooserPlayerToAnimGraph(*TestRunner, AnimBP, Chooser), TEXT("Chooser Player added to the AnimGraph")));
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, AnimBP), TEXT("AnimBP compiles")));

		// Add a Bool column, value Any, its input bound to the AnimBP's Bool variable (Context Data class = the AnimBP). Bound
		// straight after adding it: an unbound column makes the table log "Missing property binding" on every edit.
		ASSERT_THAT(IsTrue(FLib::GetNumParameters(Chooser) >= 1, TEXT("Table has a Context Data entry")));
		TestRunner->TestTrue(TEXT("Context Data class = AnimBP"), FLib::SetParameterProperty(Chooser, 0, TEXT("Class"), AnimBP->GeneratedClass->GetPathName()));
		TestRunner->TestEqual(TEXT("AddColumn(Bool)"), FLib::AddColumn(Chooser, TEXT("BoolColumn")), 0);
		TestRunner->TestTrue(TEXT("Bool column input bound to the AnimBP Bool variable"), FLib::SetColumnInputBinding(Chooser, 0, 0, { BoolVarName }));
		TestRunner->TestTrue(TEXT("Bool cell set to Any"), FLib::SetCellValue(Chooser, 0, 0, TEXT("MatchAny")));
		{
			int32 BoundParam = INDEX_NONE;
			TArray<FName> Chain;
			TestRunner->TestTrue(TEXT("Bool column binding reads back"), FLib::GetColumnInputBinding(Chooser, 0, BoundParam, Chain));
			TestRunner->TestTrue(TEXT("Bool column bound to Context Data 0 / the Bool variable"), BoundParam == 0 && Chain.Num() == 1 && Chain[0] == BoolVarName);
		}
		{
			const FBoolProperty* BoolVar = CastField<FBoolProperty>(AnimBP->GeneratedClass->FindPropertyByName(BoolVarName));
			ASSERT_THAT(IsNotNull(BoolVar, TEXT("AnimBP generated class has the Bool variable")));
			TestRunner->TestFalse(TEXT("Bool variable default is false"), BoolVar->GetPropertyValue_InContainer(AnimBP->GeneratedClass->GetDefaultObject()));
		}
		// Recompile so the AnimBP picks up the edited table
		ASSERT_THAT(IsFalse(TestRunner->HasAnyErrors(), TEXT("Chooser Table set up without errors")));
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, AnimBP), TEXT("AnimBP recompiles with the edited table")));

		// Character Blueprint: Skeletal Mesh = SK_Mannequin, Anim Class = the AnimBP
		UBlueprintFactory* BPFactory = NewObject<UBlueprintFactory>();
		BPFactory->ParentClass = ACharacter::StaticClass();
		UBlueprint* CharacterBP = Cast<UBlueprint>(FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get()
			.CreateAsset(TEXT("BP_TC10746_Character"), Folder, UBlueprint::StaticClass(), BPFactory));
		ASSERT_THAT(IsNotNull(CharacterBP, TEXT("Character Blueprint asset created")));
		CreatedAssets.Add(CharacterBP);
		{
			ACharacter* CDO = CharacterBP->GeneratedClass->GetDefaultObject<ACharacter>();
			CDO->GetMesh()->SetSkeletalMeshAsset(Content.Mesh);
			CDO->GetMesh()->SetAnimationMode(EAnimationMode::AnimationBlueprint);
			CDO->GetMesh()->SetAnimInstanceClass(AnimBP->GeneratedClass);
			FBlueprintEditorUtils::MarkBlueprintAsModified(CharacterBP);
		}
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, CharacterBP), TEXT("Character BP compiles")));
		{
			const ACharacter* CDO = CharacterBP->GeneratedClass->GetDefaultObject<ACharacter>();
			TestRunner->TestTrue(TEXT("Character BP keeps Anim Class = AnimBP after compile"), CDO->GetMesh()->GetAnimClass() == AnimBP->GeneratedClass);
		}

		// Step 2: the AnimBP preview (a mesh driven by the AnimBP) and Step 3: the Character BP instance, both ticked with controls.
		// Actors live in the spawner's world, which is destroyed after the test.
		ASkeletalMeshActor& AnimBPActor = Spawner.SpawnActor<ASkeletalMeshActor>();
		USkeletalMeshComponent* AnimBPMesh = AnimBPActor.GetSkeletalMeshComponent();
		ForceAlwaysEvaluate(AnimBPMesh);
		AnimBPMesh->SetSkeletalMeshAsset(Content.Mesh);
		AnimBPMesh->SetAnimInstanceClass(AnimBP->GeneratedClass);

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		ACharacter& Character = Spawner.SpawnActorAt<ACharacter>(FVector(300, 0, 0), FRotator::ZeroRotator, Params, CharacterBP->GeneratedClass);
		USkeletalMeshComponent* CharacterMesh = Character.GetMesh();
		ForceAlwaysEvaluate(CharacterMesh);

		USkeletalMeshComponent* IdleControl = SpawnControlMesh(&World, Content.Mesh, Content.Idle, FVector(600, 0, 0));
		USkeletalMeshComponent* RunControl = SpawnControlMesh(&World, Content.Mesh, Content.Run, FVector(900, 0, 0));

		TickWorld(&World, NumFrames, FrameDelta);

		TestRunner->TestTrue(TEXT("AnimBP mesh runs an instance of the AnimBP"), AnimBPMesh->GetAnimInstance() && AnimBPMesh->GetAnimInstance()->GetClass() == AnimBP->GeneratedClass);
		AssertPlaying(*TestRunner, TEXT("Animation Blueprint"), AnimBPMesh, Content.Idle, IdleControl, RunControl);

		TestRunner->TestTrue(TEXT("Character mesh runs an instance of the AnimBP"), CharacterMesh->GetAnimInstance() && CharacterMesh->GetAnimInstance()->GetClass() == AnimBP->GeneratedClass);
		AssertPlaying(*TestRunner, TEXT("Character Blueprint"), CharacterMesh, Content.Idle, IdleControl, RunControl);
	}

	/**
	 * UE-TC-10750: Chooser golden path. Two Asset rows (MF_Idle, MF_Run_Fwd), a Float Difference column (0 / 600) bound to a
	 * public Float variable of the AnimBP set as the table's Context Data. Expected: MF_Idle plays at 0, MF_Run_Fwd at 600.
	 */
	TEST_METHOD_WITH_TAGS(GoldenPathFloatBinding, "[UE-TC-10750]")
	{
		UWorld& World = Spawner.GetWorld();
		FCaseContent Content;
		ASSERT_THAT(IsTrue(LoadCaseContent(*TestRunner, Content), TEXT("Case content loads")));

		const FString Folder = MakeScratchFolder(TEXT("TC10750"));
		TArray<UObject*> CreatedAssets;
		ON_SCOPE_EXIT
		{
			DeleteAssets(CreatedAssets);
		};

		// Preconditions: Chooser Table + AnimBP (SK_Mannequin) with a public Float variable
		UChooserTable* Chooser = CreateAnimationChooserAsset(Folder, TEXT("CT_TC10750"));
		ASSERT_THAT(IsNotNull(Chooser, TEXT("Chooser Table asset created")));
		CreatedAssets.Add(Chooser);

		UAnimBlueprint* AnimBP = CreateAnimBlueprintAsset(Folder, TEXT("ABP_TC10750"), Content.Skeleton, Content.Mesh);
		ASSERT_THAT(IsNotNull(AnimBP, TEXT("Animation Blueprint asset created")));
		CreatedAssets.Add(AnimBP);

		const FName VarName(TEXT("ChooserSpeed"));
		FEdGraphPinType FloatType;
		FloatType.PinCategory = UEdGraphSchema_K2::PC_Real;
		FloatType.PinSubCategory = UEdGraphSchema_K2::PC_Double; // "Float" in the My Blueprint panel
		ASSERT_THAT(IsTrue(FBlueprintEditorUtils::AddMemberVariable(AnimBP, VarName, FloatType, TEXT("0.0")), TEXT("Float variable added to the AnimBP")));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(AnimBP, VarName, false); // public (eye icon)
		ASSERT_THAT(IsTrue(AddChooserPlayerToAnimGraph(*TestRunner, AnimBP, Chooser), TEXT("Chooser Player added to the AnimGraph")));
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, AnimBP), TEXT("AnimBP compiles")));

		// Step 2: create a row with an Asset result - asset is empty but the row is added
		TestRunner->TestEqual(TEXT("Step 2: AddRow(Asset) returns row 0"), FLib::AddRow(Chooser, TEXT("AssetChooser")), 0);
		TestRunner->TestEqual(TEXT("Step 2: one row"), FLib::GetNumRows(Chooser), 1);
		const FString EmptyAsset = FLib::GetRowResultProperty(Chooser, 0, TEXT("Asset"));
		TestRunner->TestTrue(*FString::Printf(TEXT("Step 2: row asset is empty (got '%s')"), *EmptyAsset), EmptyAsset.IsEmpty() || EmptyAsset == TEXT("None"));
		// Step 3: MF_Idle
		TestRunner->TestTrue(TEXT("Step 3: set MF_Idle"), FLib::SetRowResultProperty(Chooser, 0, TEXT("Asset"), Content.Idle->GetPathName()));
		TestRunner->TestTrue(TEXT("Step 3: MF_Idle is in row 0"), FLib::GetRowResultProperty(Chooser, 0, TEXT("Asset")).Contains(TEXT("MF_Idle")));
		// Step 4: second row MF_Run_Fwd
		TestRunner->TestEqual(TEXT("Step 4: AddRow(Asset) returns row 1"), FLib::AddRow(Chooser, TEXT("AssetChooser")), 1);
		TestRunner->TestTrue(TEXT("Step 4: set MF_Run_Fwd"), FLib::SetRowResultProperty(Chooser, 1, TEXT("Asset"), Content.Run->GetPathName()));
		TestRunner->TestTrue(TEXT("Step 4: MF_Run_Fwd is in row 1"), FLib::GetRowResultProperty(Chooser, 1, TEXT("Asset")).Contains(TEXT("MF_Run_Fwd")));
		// Steps 6-8: Table Settings > Context Data: class = the new AnimBP (the Animation Chooser type already has one entry)
		ASSERT_THAT(IsTrue(FLib::GetNumParameters(Chooser) >= 1, TEXT("Step 7: table has a Context Data entry")));
		TestRunner->TestTrue(TEXT("Step 8: Context Data class = AnimBP"), FLib::SetParameterProperty(Chooser, 0, TEXT("Class"), AnimBP->GeneratedClass->GetPathName()));
		TestRunner->TestTrue(TEXT("Step 8: Context Data reads back the AnimBP"), FLib::GetParameterProperty(Chooser, 0, TEXT("Class")).Contains(AnimBP->GetName()));
		// Step 5: Float Difference column. Step 9: bind its input to the AnimBP float variable. (Bound straight after adding it:
		// an unbound column makes the table log "Missing property binding" on every edit.)
		TestRunner->TestEqual(TEXT("Step 5: AddColumn(Float Difference)"), FLib::AddColumn(Chooser, TEXT("FloatDistanceColumn")), 0);
		TestRunner->TestTrue(TEXT("Step 9: bind Float Difference input to the AnimBP float"), FLib::SetColumnInputBinding(Chooser, 0, 0, { VarName }));
		{
			int32 BoundParam = INDEX_NONE;
			TArray<FName> Chain;
			TestRunner->TestTrue(TEXT("Step 9: binding reads back"), FLib::GetColumnInputBinding(Chooser, 0, BoundParam, Chain));
			TestRunner->TestTrue(TEXT("Step 9: bound to Context Data 0 / the float variable"), BoundParam == 0 && Chain.Num() == 1 && Chain[0] == VarName);
		}
		// Step 5: 0.0 for MF_Idle, 600.0 for MF_Run_Fwd (cell type FChooserFloatDistanceRowData)
		TestRunner->TestTrue(TEXT("Step 5: MF_Idle cell = 0.0"), FLib::SetCellValue(Chooser, 0, 0, TEXT("(Value=0.0)")));
		TestRunner->TestTrue(TEXT("Step 5: MF_Run_Fwd cell = 600.0"), FLib::SetCellValue(Chooser, 0, 1, TEXT("(Value=600.0)")));
		AddInfo(FString::Printf(TEXT("Float Difference cells: '%s' / '%s'"), *FLib::GetCellValue(Chooser, 0, 0), *FLib::GetCellValue(Chooser, 0, 1)));
		TestRunner->TestTrue(TEXT("Step 5: MF_Run_Fwd cell reads back 600"), FLib::GetCellValue(Chooser, 0, 1).Contains(TEXT("Value=600")));
		ASSERT_THAT(IsFalse(TestRunner->HasAnyErrors(), TEXT("Chooser Table set up without errors")));
		// Recompile so the AnimBP picks up the edited table (as the editor does when the AnimBP is next compiled)
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, AnimBP), TEXT("AnimBP recompiles with the edited table")));

		auto RunInWorld = [this, &World, &Content, AnimBP](const TCHAR* Phase, UAnimSequence* Expected, UAnimSequence* Other)
		{
			// Placing the AnimBP in the level creates a skeletal mesh actor using the AnimBP and its preview mesh
			ASkeletalMeshActor& Actor = Spawner.SpawnActor<ASkeletalMeshActor>();
			USkeletalMeshComponent* Mesh = Actor.GetSkeletalMeshComponent();
			ForceAlwaysEvaluate(Mesh);
			Mesh->SetSkeletalMeshAsset(Content.Mesh);
			Mesh->SetAnimInstanceClass(AnimBP->GeneratedClass);
			USkeletalMeshComponent* ExpectedControl = SpawnControlMesh(&World, Content.Mesh, Expected, FVector(300, 0, 0));
			USkeletalMeshComponent* OtherControl = SpawnControlMesh(&World, Content.Mesh, Other, FVector(600, 0, 0));

			TickWorld(&World, NumFrames, FrameDelta);
			AssertPlaying(*TestRunner, Phase, Mesh, Expected, ExpectedControl, OtherControl);

			Actor.Destroy();
			ExpectedControl->GetOwner()->Destroy();
			OtherControl->GetOwner()->Destroy();
		};

		// Step 10: variable = 0.0 -> Idle
		FNumericProperty* NumericVar = CastField<FNumericProperty>(AnimBP->GeneratedClass->FindPropertyByName(VarName));
		if (!NumericVar || !NumericVar->IsFloatingPoint())
		{
			ASSERT_FAIL(TEXT("AnimBP generated class has the float variable"));
		}
		TestRunner->TestEqual(TEXT("Step 10: variable default is 0"),
			(float)NumericVar->GetFloatingPointPropertyValue(NumericVar->ContainerPtrToValuePtr<void>(AnimBP->GeneratedClass->GetDefaultObject())), 0.f);
		RunInWorld(TEXT("Step 10 (float=0)"), Content.Idle, Content.Run);

		// Step 11: set the variable to 600 in the AnimBP defaults, compile, run again -> MF_Run_Fwd
		NumericVar->SetFloatingPointPropertyValue(NumericVar->ContainerPtrToValuePtr<void>(AnimBP->GeneratedClass->GetDefaultObject()), 600.0);
		FBlueprintEditorUtils::MarkBlueprintAsModified(AnimBP);
		ASSERT_THAT(IsTrue(CompileBlueprintChecked(*TestRunner, AnimBP), TEXT("AnimBP compiles with the new default")));
		NumericVar = CastField<FNumericProperty>(AnimBP->GeneratedClass->FindPropertyByName(VarName));
		if (!NumericVar)
		{
			ASSERT_FAIL(TEXT("Float variable still present after compile"));
		}
		TestRunner->TestEqual(TEXT("Step 11: variable default is 600 after compile"),
			(float)NumericVar->GetFloatingPointPropertyValue(NumericVar->ContainerPtrToValuePtr<void>(AnimBP->GeneratedClass->GetDefaultObject())), 600.f);
		RunInWorld(TEXT("Step 11 (float=600)"), Content.Run, Content.Idle);
	}
};
