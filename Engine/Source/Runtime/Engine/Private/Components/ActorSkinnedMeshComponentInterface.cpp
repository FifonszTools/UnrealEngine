// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/ActorSkinnedMeshComponentInterface.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "ComponentReregisterContext.h"
#include "ReferenceSkeleton.h"

#if WITH_EDITOR
void FActorSkinnedMeshComponentInterface::PostAssetCompilation()
{
	USkinnedMeshComponent::GetSkinnedMeshComponent(this)->PostAssetCompilation();
}

void FActorSkinnedMeshComponentInterface::PostSkeletalHierarchyChange()
{
	FComponentReregisterContext Context(USkinnedMeshComponent::GetSkinnedMeshComponent(this));
}
#endif

USkinnedAsset* FActorSkinnedMeshComponentInterface::GetSkinnedAsset() const
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->GetSkinnedAsset();
}

FSkeletalMeshObject* FActorSkinnedMeshComponentInterface::GetMeshObject() const
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->MeshObject;
}

int32 FActorSkinnedMeshComponentInterface::GetPredictedLODLevel() const
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->GetPredictedLODLevel();
}

int32 FActorSkinnedMeshComponentInterface::GetRenderLODIndex() const
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->GetRenderLODIndex();
}

const UE::Anim::FMeshAttributeContainer* FActorSkinnedMeshComponentInterface::GetCustomAttributes() const
{
	// Only skeletal mesh components evaluate animation, and so attributes.
	const USkeletalMeshComponent* SkeletalMeshComponent = Cast<USkeletalMeshComponent>(USkinnedMeshComponent::GetSkinnedMeshComponent(this));
	return SkeletalMeshComponent ? &SkeletalMeshComponent->GetCustomAttributes() : nullptr;
}

const FSkinWeightVertexBuffer* FActorSkinnedMeshComponentInterface::GetSkinWeightBuffer(int32 LODIndex) const
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->GetSkinWeightBuffer(LODIndex);
}

TConstArrayView<FTransform> FActorSkinnedMeshComponentInterface::GetPoseComponentSpaceTransforms(const FReferenceSkeleton& InRefSkeleton, TArray<FTransform>& OutScratchTransforms) const
{
	const USkinnedMeshComponent* Component = USkinnedMeshComponent::GetSkinnedMeshComponent(this);
	const USkinnedMeshComponent* LeaderPoseComponent = Component->LeaderPoseComponent.Get();
	const TArray<int32>& LeaderBoneMap = Component->GetLeaderBoneMap();
	if (!LeaderPoseComponent || LeaderBoneMap.Num() != InRefSkeleton.GetNum())
	{
		const USkinnedMeshComponent* PoseComponent = LeaderPoseComponent ? LeaderPoseComponent : Component;
		return PoseComponent->GetComponentSpaceTransforms();
	}

	// A leader pose follower has no transforms of its own, so it poses like its skinning does.
	// Through the leader bone map, a mapped bone takes the leader's transform and a bone hidden on the leader collapses onto its parent.
	// Unmapped bones and bones outside the leader's valid mesh pose compose their ref pose onto the parent.
	// Parents precede children, so the parent is always filled.
	const TArray<FTransform>& InitialBoneSpaceTransforms = InRefSkeleton.GetRefBonePose();
	const TArray<FTransform>& LeaderComponentSpaceTransforms = LeaderPoseComponent->GetComponentSpaceTransforms();
	const TArray<uint8>& LeaderBoneVisibilityStates = LeaderPoseComponent->GetBoneVisibilityStates();
	const TBitArray<>& LeaderValidMeshPose = LeaderPoseComponent->GetValidMeshPoseTransforms();
	const bool bCheckLeaderValidMeshPose = UE::Anim::bUseSafeMeshPoseIndices && !LeaderValidMeshPose.IsEmpty();
#if !UE_BUILD_SHIPPING
	const bool bForceShowHiddenBones = GSkinnedMeshForceShowHiddenBones;
#else
	const bool bForceShowHiddenBones = false;
#endif
	OutScratchTransforms.SetNumUninitialized(InRefSkeleton.GetNum());
	for (int32 BoneIndex = 0; BoneIndex < OutScratchTransforms.Num(); ++BoneIndex)
	{
		const int32 LeaderBoneIndex = LeaderBoneMap[BoneIndex];
		const int32 ParentIndex = InRefSkeleton.GetParentIndex(BoneIndex);
		const bool bLeaderBoneHasValidPose = !bCheckLeaderValidMeshPose || (LeaderValidMeshPose.IsValidIndex(LeaderBoneIndex) && LeaderValidMeshPose[LeaderBoneIndex]);
		if (!LeaderComponentSpaceTransforms.IsValidIndex(LeaderBoneIndex) || !bLeaderBoneHasValidPose)
		{
			const FTransform& RefBoneTransform = InitialBoneSpaceTransforms[BoneIndex];
			OutScratchTransforms[BoneIndex] = ParentIndex != INDEX_NONE ? RefBoneTransform * OutScratchTransforms[ParentIndex] : RefBoneTransform;
			continue;
		}

		const bool bIsLeaderBoneHidden = !bForceShowHiddenBones && LeaderBoneVisibilityStates.IsValidIndex(LeaderBoneIndex) && LeaderBoneVisibilityStates[LeaderBoneIndex] != BVS_Visible;
		if (bIsLeaderBoneHidden && ParentIndex != INDEX_NONE)
		{
			FTransform HiddenBoneTransform = OutScratchTransforms[ParentIndex];
			HiddenBoneTransform.SetScale3D(FVector::ZeroVector);
			OutScratchTransforms[BoneIndex] = HiddenBoneTransform;
			continue;
		}

		OutScratchTransforms[BoneIndex] = LeaderComponentSpaceTransforms[LeaderBoneIndex];
	}
	return OutScratchTransforms;
}

IPrimitiveComponent* FActorSkinnedMeshComponentInterface::GetPrimitiveComponentInterface()
{
	return USkinnedMeshComponent::GetSkinnedMeshComponent(this)->GetPrimitiveComponentInterface();
}
