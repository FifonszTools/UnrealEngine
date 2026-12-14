// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChooserAnimTestUtils.h"

#include "AnimGraphNode_ChooserPlayer.h"
#include "AnimGraphNode_Root.h"
#include "AnimationGraphSchema.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimSequence.h"
#include "Animation/SkeletalMeshActor.h"
#include "AssetToolsModule.h"
#include "BlendStack/AnimNode_BlendStack.h"
#include "Chooser.h"
#include "ChooserInitializer.h"
#include "Components/SkeletalMeshComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/Skeleton.h"
#include "Engine/World.h"
#include "Factories/AnimBlueprintFactory.h"
#include "IAssetTools.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Guid.h"
#include "Misc/AutomationTest.h"
#include "ObjectTools.h"
#include "StructUtils/InstancedStruct.h"

namespace UE::ChooserCQTests
{

FString MakeScratchFolder(const TCHAR* Prefix)
{
	return FString::Printf(TEXT("/Game/CQTestTemp/%s_%s"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Short));
}

static IAssetTools& AssetTools()
{
	return FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
}

UChooserTable* CreateAnimationChooserAsset(const FString& Folder, const FString& Name)
{
	// UChooserTableFactory is private to ChooserEditor; drive it by reflection exactly as the Create Chooser Table dialog does
	// (Chooser Type = "Animation Chooser").
	UClass* FactoryClass = FindObject<UClass>(nullptr, TEXT("/Script/ChooserEditor.ChooserTableFactory"));
	UScriptStruct* InitializerStruct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/ChooserEditor.ChooserPlayerInitializer"));
	if (!FactoryClass || !InitializerStruct)
	{
		return nullptr;
	}
	UFactory* Factory = NewObject<UFactory>(GetTransientPackage(), FactoryClass);
	FStructProperty* InitializerProperty = FindFProperty<FStructProperty>(FactoryClass, TEXT("ChooserInitializer"));
	if (!InitializerProperty)
	{
		return nullptr;
	}
	InitializerProperty->ContainerPtrToValuePtr<FInstancedStruct>(Factory)->InitializeAs(InitializerStruct);

	return Cast<UChooserTable>(AssetTools().CreateAsset(Name, Folder, UChooserTable::StaticClass(), Factory));
}

UAnimBlueprint* CreateAnimBlueprintAsset(const FString& Folder, const FString& Name, USkeleton* Skeleton, USkeletalMesh* Mesh)
{
	UAnimBlueprintFactory* Factory = NewObject<UAnimBlueprintFactory>();
	Factory->BlueprintType = BPTYPE_Normal;
	Factory->ParentClass = UAnimInstance::StaticClass();
	Factory->TargetSkeleton = Skeleton;
	Factory->PreviewSkeletalMesh = Mesh;
	Factory->bTemplate = false;
	return Cast<UAnimBlueprint>(AssetTools().CreateAsset(Name, Folder, UAnimBlueprint::StaticClass(), Factory));
}

static UEdGraphPin* FindPosePin(UEdGraphNode* Node, EEdGraphPinDirection Direction)
{
	for (UEdGraphPin* Pin : Node->Pins)
	{
		if (Pin && Pin->Direction == Direction && UAnimationGraphSchema::IsPosePin(Pin->PinType))
		{
			return Pin;
		}
	}
	return nullptr;
}

bool AddChooserPlayerToAnimGraph(FAutomationTestBase& Test, UAnimBlueprint* AnimBP, UChooserTable* Table)
{
	UEdGraph* AnimGraph = nullptr;
	for (UEdGraph* Graph : AnimBP->FunctionGraphs)
	{
		if (Graph && Graph->GetFName() == UEdGraphSchema_K2::GN_AnimGraph)
		{
			AnimGraph = Graph;
		}
	}
	if (!AnimGraph)
	{
		Test.AddError(TEXT("Animation Blueprint has no AnimGraph"));
		return false;
	}

	UAnimGraphNode_Root* Root = nullptr;
	for (UEdGraphNode* Node : AnimGraph->Nodes)
	{
		if (UAnimGraphNode_Root* AsRoot = Cast<UAnimGraphNode_Root>(Node))
		{
			Root = AsRoot;
		}
	}
	if (!Root)
	{
		Test.AddError(TEXT("AnimGraph has no Output Pose node"));
		return false;
	}

	// Right click > Chooser Player
	FGraphNodeCreator<UAnimGraphNode_ChooserPlayer> Creator(*AnimGraph);
	UAnimGraphNode_ChooserPlayer* ChooserNode = Creator.CreateNode(false);
	ChooserNode->NodePosX = Root->NodePosX - 400;
	ChooserNode->NodePosY = Root->NodePosY;
	Creator.Finalize();

	// Details: Chooser = Evaluate Chooser, Chooser = <Table>
	UScriptStruct* EvaluateChooserStruct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Chooser.EvaluateChooser"));
	if (!EvaluateChooserStruct)
	{
		Test.AddError(TEXT("Evaluate Chooser struct not found"));
		return false;
	}
	ChooserNode->Node.Chooser.InitializeAs(EvaluateChooserStruct);
	reinterpret_cast<FEvaluateChooser*>(ChooserNode->Node.Chooser.GetMutableMemory())->Chooser = Table;

	// Connect to Output Pose
	UEdGraphPin* OutPin = FindPosePin(ChooserNode, EGPD_Output);
	UEdGraphPin* InPin = FindPosePin(Root, EGPD_Input);
	if (!OutPin || !InPin)
	{
		Test.AddError(TEXT("Could not find pose pins on Chooser Player / Output Pose"));
		return false;
	}
	const bool bConnected = AnimGraph->GetSchema()->TryCreateConnection(OutPin, InPin);
	Test.TestTrue(TEXT("Chooser Player pose output connects to the Output Pose"), bConnected);

	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(AnimBP);
	return bConnected;
}

bool CompileBlueprintChecked(FAutomationTestBase& Test, UBlueprint* Blueprint)
{
	FCompilerResultsLog Results;
	Results.SetSourcePath(Blueprint->GetPathName());
	Results.bSilentMode = true;
	FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection, &Results);
	for (const TSharedRef<FTokenizedMessage>& Message : Results.Messages)
	{
		if (Message->GetSeverity() == EMessageSeverity::Error)
		{
			Test.AddError(FString::Printf(TEXT("Compiling %s: %s"), *Blueprint->GetName(), *Message->ToText().ToString()));
		}
	}
	const bool bOk = Results.NumErrors == 0 && Blueprint->Status != BS_Error && Blueprint->GeneratedClass != nullptr;
	Test.TestTrue(*FString::Printf(TEXT("%s compiles without errors"), *Blueprint->GetName()), bOk);
	return bOk;
}

void ForceAlwaysEvaluate(USkeletalMeshComponent* Component)
{
	Component->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	Component->bEnableUpdateRateOptimizations = false;
}

USkeletalMeshComponent* SpawnControlMesh(UWorld* World, USkeletalMesh* Mesh, UAnimSequence* Anim, const FVector& Location)
{
	ASkeletalMeshActor* Actor = World->SpawnActor<ASkeletalMeshActor>(Location, FRotator::ZeroRotator);
	USkeletalMeshComponent* Component = Actor->GetSkeletalMeshComponent();
	ForceAlwaysEvaluate(Component);
	Component->SetSkeletalMeshAsset(Mesh);
	Component->PlayAnimation(Anim, true);
	return Component;
}

void TickWorld(UWorld* World, int32 NumFrames, float DeltaSeconds)
{
	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		// Pose ticks are de-duplicated per engine frame; advance the counter so every world tick evaluates animation.
		++GFrameCounter;
		World->Tick(LEVELTICK_All, DeltaSeconds);
	}
}

float MaxBoneTranslationDelta(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B)
{
	TConstArrayView<FTransform> PoseA = A->GetComponentSpaceTransforms();
	TConstArrayView<FTransform> PoseB = B->GetComponentSpaceTransforms();
	if (PoseA.Num() == 0 || PoseA.Num() != PoseB.Num())
	{
		return TNumericLimits<float>::Max();
	}
	float MaxDelta = 0.f;
	for (int32 Index = 0; Index < PoseA.Num(); ++Index)
	{
		MaxDelta = FMath::Max(MaxDelta, (float)FVector::Dist(PoseA[Index].GetLocation(), PoseB[Index].GetLocation()));
	}
	return MaxDelta;
}

float MaxBoneRotationDeltaDeg(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B)
{
	TConstArrayView<FTransform> PoseA = A->GetComponentSpaceTransforms();
	TConstArrayView<FTransform> PoseB = B->GetComponentSpaceTransforms();
	if (PoseA.Num() == 0 || PoseA.Num() != PoseB.Num())
	{
		return TNumericLimits<float>::Max();
	}
	float MaxDelta = 0.f;
	for (int32 Index = 0; Index < PoseA.Num(); ++Index)
	{
		const FQuat QA = PoseA[Index].GetRotation().GetNormalized();
		const FQuat QB = PoseB[Index].GetRotation().GetNormalized();
		MaxDelta = FMath::Max(MaxDelta, (float)FMath::RadiansToDegrees(QA.AngularDistance(QB)));
	}
	return MaxDelta;
}

float MaxBoneScaleDelta(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B)
{
	TConstArrayView<FTransform> PoseA = A->GetComponentSpaceTransforms();
	TConstArrayView<FTransform> PoseB = B->GetComponentSpaceTransforms();
	if (PoseA.Num() == 0 || PoseA.Num() != PoseB.Num())
	{
		return TNumericLimits<float>::Max();
	}
	float MaxDelta = 0.f;
	for (int32 Index = 0; Index < PoseA.Num(); ++Index)
	{
		MaxDelta = FMath::Max(MaxDelta, (float)(PoseA[Index].GetScale3D() - PoseB[Index].GetScale3D()).GetAbsMax());
	}
	return MaxDelta;
}

float MaxDeltaFromRefPose(const USkeletalMeshComponent* A)
{
	const USkeletalMesh* Mesh = A->GetSkeletalMeshAsset();
	TConstArrayView<FTransform> Pose = A->GetComponentSpaceTransforms();
	if (!Mesh || Pose.Num() == 0)
	{
		return 0.f;
	}
	const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();
	const TArray<FTransform>& Local = RefSkeleton.GetRefBonePose();
	TArray<FTransform> RefComponentSpace;
	RefComponentSpace.SetNum(Local.Num());
	float MaxDelta = 0.f;
	for (int32 Index = 0; Index < Local.Num() && Index < Pose.Num(); ++Index)
	{
		const int32 Parent = RefSkeleton.GetParentIndex(Index);
		RefComponentSpace[Index] = Parent == INDEX_NONE ? Local[Index] : Local[Index] * RefComponentSpace[Parent];
		MaxDelta = FMath::Max(MaxDelta, (float)FVector::Dist(RefComponentSpace[Index].GetLocation(), Pose[Index].GetLocation()));
	}
	return MaxDelta;
}

static const FAnimNode_BlendStack_Standalone* FindChooserPlayerNode(const USkeletalMeshComponent* Component)
{
	UAnimInstance* AnimInstance = Component ? Component->GetAnimInstance() : nullptr;
	const IAnimClassInterface* AnimClass = AnimInstance ? IAnimClassInterface::GetFromClass(AnimInstance->GetClass()) : nullptr;
	if (AnimClass)
	{
		for (FStructProperty* Property : AnimClass->GetAnimNodeProperties())
		{
			if (Property->Struct && Property->Struct->GetFName() == FName(TEXT("AnimNode_ChooserPlayer")))
			{
				return Property->ContainerPtrToValuePtr<FAnimNode_BlendStack_Standalone>(AnimInstance);
			}
		}
	}
	return nullptr;
}

float GetChooserPlayerTime(const USkeletalMeshComponent* Component)
{
	const FAnimNode_BlendStack_Standalone* Node = FindChooserPlayerNode(Component);
	return Node && Node->GetAnimAsset() ? Node->GetAccumulatedTime() : -1.f;
}

void PoseControlAt(USkeletalMeshComponent* Control, float Time)
{
	Control->SetPosition(Time, /*bFireNotifies*/ false);
	Control->TickAnimation(0.f, false);
	Control->RefreshBoneTransforms();
}

UAnimationAsset* GetChooserPlayerAsset(const USkeletalMeshComponent* Component)
{
	UAnimInstance* AnimInstance = Component ? Component->GetAnimInstance() : nullptr;
	const IAnimClassInterface* AnimClass = AnimInstance ? IAnimClassInterface::GetFromClass(AnimInstance->GetClass()) : nullptr;
	if (!AnimClass)
	{
		return nullptr;
	}
	for (FStructProperty* Property : AnimClass->GetAnimNodeProperties())
	{
		if (Property->Struct && Property->Struct->GetFName() == FName(TEXT("AnimNode_ChooserPlayer")))
		{
			// FAnimNode_ChooserPlayer's first base is FAnimNode_BlendStack_Standalone.
			const FAnimNode_BlendStack_Standalone* Node = Property->ContainerPtrToValuePtr<FAnimNode_BlendStack_Standalone>(AnimInstance);
			return Node->GetAnimAsset();
		}
	}
	return nullptr;
}

void DeleteAssets(const TArray<UObject*>& Assets)
{
	TArray<UObject*> Valid;
	for (UObject* Asset : Assets)
	{
		if (IsValid(Asset))
		{
			Valid.Add(Asset);
		}
	}
	if (Valid.Num() > 0)
	{
		ObjectTools::ForceDeleteObjects(Valid, /*ShowConfirmation*/ false);
	}
}

} // namespace UE::ChooserCQTests
