// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

class UAnimBlueprint;
class UAnimSequence;
class UAnimationAsset;
class UBlueprint;
class UChooserTable;
class FAutomationTestBase;
class USkeletalMesh;
class USkeleton;
class USkeletalMeshComponent;
class UWorld;

namespace UE::ChooserCQTests
{
	// Content used by the QMetry cases (ContentExamples is not in this repository; QAGame ships the same Mannequin assets).
	// In UE5 Mannequin content SK_Mannequin is the Skeleton; the skeletal mesh for the MF_ (Quinn) animations is SKM_Quinn.
	inline const TCHAR* MannequinSkeletonPath = TEXT("/Game/Characters/Mannequins/Meshes/SK_Mannequin.SK_Mannequin");
	inline const TCHAR* MannequinMeshPath = TEXT("/Game/Characters/Mannequins/Meshes/SKM_Quinn.SKM_Quinn");
	inline const TCHAR* IdleAnimPath = TEXT("/Game/Characters/Mannequins/Animations/Quinn/MF_Idle.MF_Idle");
	inline const TCHAR* RunFwdAnimPath = TEXT("/Game/Characters/Mannequins/Animations/Quinn/MF_Run_Fwd.MF_Run_Fwd");

	/** Unique /Game folder for one test run, so assets created through the Content Browser path never collide. */
	FString MakeScratchFolder(const TCHAR* Prefix);

	/** Creates an Animation Chooser table asset via IAssetTools::CreateAsset + UChooserTableFactory (the Content Browser path). */
	UChooserTable* CreateAnimationChooserAsset(const FString& Folder, const FString& Name);

	/** Creates an Animation Blueprint asset targeting Skeleton (preview mesh Mesh) via IAssetTools::CreateAsset + UAnimBlueprintFactory. */
	UAnimBlueprint* CreateAnimBlueprintAsset(const FString& Folder, const FString& Name, USkeleton* Skeleton, USkeletalMesh* Mesh);

	/** Places a Chooser Player node in the AnimGraph, sets Chooser = Evaluate Chooser(Table) and connects it to the Output Pose. */
	bool AddChooserPlayerToAnimGraph(FAutomationTestBase& Test, UAnimBlueprint* AnimBP, UChooserTable* Table);

	/** Compiles a blueprint and records an error on Test for every compiler error. */
	bool CompileBlueprintChecked(FAutomationTestBase& Test, UBlueprint* Blueprint);

	/** Configures a component so it evaluates its pose every tick even though nothing renders it. */
	void ForceAlwaysEvaluate(USkeletalMeshComponent* Component);

	/** Spawns a skeletal mesh actor that plays Anim directly (single node instance); the reference pose for comparisons. */
	USkeletalMeshComponent* SpawnControlMesh(UWorld* World, USkeletalMesh* Mesh, UAnimSequence* Anim, const FVector& Location);

	/** Ticks the world NumFrames times with a fixed DeltaSeconds. */
	void TickWorld(UWorld* World, int32 NumFrames, float DeltaSeconds);

	/** Max per-bone component-space translation difference (cm) between two components on the same skeleton. */
	float MaxBoneTranslationDelta(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B);

	/** Max per-bone component-space rotation difference (degrees) between two components on the same skeleton. */
	float MaxBoneRotationDeltaDeg(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B);

	/** Max per-bone component-space scale difference (any axis) between two components on the same skeleton. */
	float MaxBoneScaleDelta(const USkeletalMeshComponent* A, const USkeletalMeshComponent* B);

	/** Max per-bone component-space translation difference (cm) between a component and its mesh's reference pose. */
	float MaxDeltaFromRefPose(const USkeletalMeshComponent* A);

	/** Asset the Chooser Player node of the component's anim instance is currently playing (null if none / no such node). */
	UAnimationAsset* GetChooserPlayerAsset(const USkeletalMeshComponent* Component);

	/** Accumulated play time of the Chooser Player node's current asset (-1 if none). */
	float GetChooserPlayerTime(const USkeletalMeshComponent* Component);

	/** Evaluates a single-node control mesh synchronously at Time. */
	void PoseControlAt(USkeletalMeshComponent* Control, float Time);

	/** Deletes the given assets and their packages (case postcondition). */
	void DeleteAssets(const TArray<UObject*>& Assets);
}
