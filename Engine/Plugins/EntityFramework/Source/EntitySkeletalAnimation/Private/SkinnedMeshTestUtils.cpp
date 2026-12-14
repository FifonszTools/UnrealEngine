// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SkinnedMeshTestUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "EntitySkeletalAnimation.h"
#include "Graph/AnimNext_LODPose.h"
#include "Graph/UAFSystemOutputComponent.h"
#include "HAL/IConsoleManager.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl_Skinned.h"
#include "UObject/UObjectIterator.h"

namespace UE::EntitySkeletalAnimation
{

bool FSkinnedMeshTestUtils::IsSkinned(verse::mesh_component& InMesh)
{
	return InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>() != nullptr;
}

bool FSkinnedMeshTestUtils::HasModifierStack(verse::mesh_component& InMesh)
{
	const FMeshEntityComponentImpl_Skinned* SkinnedImpl = InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>();
	return SkinnedImpl != nullptr && SkinnedImpl->HasModifierStack();
}

FUAFWeakSystemReference FSkinnedMeshTestUtils::GetRenderOutputSystemToRead(verse::mesh_component& InMesh)
{
	const FMeshEntityComponentImpl_Skinned* SkinnedImpl = InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>();
	return SkinnedImpl != nullptr ? SkinnedImpl->ResolveRenderOutputSystem() : FUAFWeakSystemReference();
}

bool FSkinnedMeshTestUtils::ReadRenderOutputPose(verse::mesh_component& InMesh, FRenderOutputPose& OutPose)
{
	OutPose = FRenderOutputPose();
	GetRenderOutputSystemToRead(InMesh).ReadComponent<FUAFSystemOutputComponent>([&OutPose](TConstStructView<FUAFSystemOutputComponent> InView)
	{
		const FUAFSystemOutputComponent& Output = InView.Get();
		const UE::UAF::FLODPoseHeap& Pose = Output.GetCurrentPose().LODPose;
		if (Output.GetCurrentPoseSerialNumber() == 0 || !Pose.IsValid())
		{
			return;
		}

		const UE::UAF::FReferencePose& RefPose = Pose.GetRefPose();
		const int32 NumBones = Pose.GetNumBones();
		OutPose.LocalTransforms.Reserve(NumBones);
		OutPose.RefLocalTransforms.Reserve(NumBones);
		for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
		{
			OutPose.LocalTransforms.Add(Pose.LocalTransformsView[BoneIndex]);
			OutPose.RefLocalTransforms.Add(RefPose.GetRefPoseTransform(static_cast<FBoneIndexType>(BoneIndex)));
		}
	});
	return !OutPose.LocalTransforms.IsEmpty();
}

void FSkinnedMeshTestUtils::SetCachedPose(verse::mesh_component& InMesh, TConstArrayView<FTransform> InComponentSpacePose, const TBitArray<>& InValidBones)
{
	check(InComponentSpacePose.Num() == InValidBones.Num());
	if (FMeshEntityComponentImpl_Skinned* SkinnedImpl = InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>())
	{
		SkinnedImpl->CachedComponentSpacePose = InComponentSpacePose;
		SkinnedImpl->CachedComponentSpacePoseValidBones = InValidBones;
	}
}

bool FSkinnedMeshTestUtils::ReadWorldPositionOffsetProxyDesc(verse::mesh_component& InMesh, bool& bOutEvaluateWorldPositionOffset, int32& OutWorldPositionOffsetDisableDistance)
{
	if (FMeshEntityComponentImpl_Skinned* SkinnedImpl = InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>())
	{
		SkinnedImpl->InitializeSceneProxyDescDynamicProperties();
		bOutEvaluateWorldPositionOffset = SkinnedImpl->SceneProxyDesc.bEvaluateWorldPositionOffset != 0;
		OutWorldPositionOffsetDisableDistance = SkinnedImpl->SceneProxyDesc.WorldPositionOffsetDisableDistance;
		return true;
	}
	return false;
}

UMeshDeformerInstance* FSkinnedMeshTestUtils::GetMeshDeformerInstanceForLOD(verse::mesh_component& InMesh, int32 InLODIndex)
{
	const FMeshEntityComponentImpl_Skinned* SkinnedImpl = InMesh.GetImplementationAs<FMeshEntityComponentImpl_Skinned>();
	return SkinnedImpl ? SkinnedImpl->DeformerHost.GetInstanceForLOD(InLODIndex) : nullptr;
}

// For play tests: Verse runs on the server, which never skins, so only the client's rendered pose is meaningful.
static FAutoConsoleCommand GDumpSkinnedMeshPoseCommand(
	TEXT("SceneGraph.Test.DumpSkinnedMeshPose"),
	TEXT("Logs, for every skinned mesh_component in every world, the component space transform of a bone in the pose it last ")
	TEXT("rendered. Usage: SceneGraph.Test.DumpSkinnedMeshPose <BoneName>"),
	FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& InArgs)
	{
		const FName BoneName = InArgs.IsEmpty() ? NAME_None : FName(*InArgs[0]);
		for (TObjectIterator<verse::mesh_component> It(RF_ClassDefaultObject | RF_ArchetypeObject); It; ++It)
		{
			const FMeshEntityComponentImpl_Skinned* SkinnedImpl = It->GetImplementationAs<FMeshEntityComponentImpl_Skinned>();
			const UWorld* World = It->GetWorld();
			if (SkinnedImpl == nullptr || World == nullptr)
			{
				continue;
			}

			FTransform BoneTransform;
			const bool bFound = SkinnedImpl->GetSocketTransform(BoneName, BoneTransform, /*bWorldSpace*/ false);
			const FVector Location = BoneTransform.GetLocation();
			UE_LOGF(LogEntitySkeletalAnimation, Display, "SKINPOSE world=%ls netmode=%d class=%ls name=%ls stack=%d external=%d bone=%ls found=%d %.3f %.3f %.3f",
				*World->GetName(), static_cast<int32>(World->GetNetMode()), *It->GetClass()->GetName(), *It->GetPathName(),
				SkinnedImpl->HasModifierStack() ? 1 : 0, SkinnedImpl->ExternalRenderOutputSystemRef.IsValid() ? 1 : 0,
				*BoneName.ToString(), bFound ? 1 : 0, Location.X, Location.Y, Location.Z);
		}
	}));

}

#endif
