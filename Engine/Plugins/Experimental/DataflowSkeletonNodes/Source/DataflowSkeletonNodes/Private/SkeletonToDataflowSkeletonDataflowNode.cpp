// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SkeletonToDataflowSkeletonDataflowNode.h"

#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "ReferenceSkeleton.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SkeletonToDataflowSkeletonDataflowNode)

#define LOCTEXT_NAMESPACE "SkeletonToDataflowSkeletonDataflowNode"

FSkeletonToDataflowSkeletonDataflowNode::FSkeletonToDataflowSkeletonDataflowNode(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid)
	: FDataflowNode(InParam, InGuid)
{
	RegisterInputConnection(&SkeletalMesh);
	RegisterInputConnection(&SkeletonAsset);
	RegisterOutputConnection(&Skeleton);
}

void FSkeletonToDataflowSkeletonDataflowNode::Evaluate(UE::Dataflow::FContext& Context, const FDataflowOutput* Out) const
{
	if (!Out->IsA(&Skeleton))
	{
		return;
	}

	const TObjectPtr<const USkeletalMesh> InSkeletalMesh = GetValue(Context, &SkeletalMesh);
	const TObjectPtr<const USkeleton> InSkeleton = GetValue(Context, &SkeletonAsset);

	const FReferenceSkeleton* RefSkeleton = nullptr;
	if (InSkeletalMesh)
	{
		RefSkeleton = &InSkeletalMesh->GetRefSkeleton();
	}
	else if (InSkeleton)
	{
		RefSkeleton = &InSkeleton->GetReferenceSkeleton();
	}

	if (!RefSkeleton)
	{
		Context.Warning(LOCTEXT("NoSource", "Set a skeletal mesh or a skeleton asset to read the skeleton from."), this, Out);
		SetValue(Context, FDataflowSkeleton(), &Skeleton);
		return;
	}

	// we copy the raw bones only : virtual bones would be lost at the first downstream edit or when the skeleton is loaded back
	FDataflowSkeleton OutSkeleton;
	{
		// the modifier rebuilds the skeleton on destruction, so it needs to go out of scope before SetValue
		FReferenceSkeletonModifier Modifier = OutSkeleton.ModifySkeleton();
		const TArray<FMeshBoneInfo>& BoneInfos = RefSkeleton->GetRawRefBoneInfo();
		const TArray<FTransform>& BonePoses = RefSkeleton->GetRawRefBonePose();
		for (int32 BoneIndex = 0; BoneIndex < BoneInfos.Num(); ++BoneIndex)
		{
			constexpr bool bAllowMultipleRoots = true;
			Modifier.Add(BoneInfos[BoneIndex], BonePoses[BoneIndex], bAllowMultipleRoots);
		}
	}
	SetValue(Context, MoveTemp(OutSkeleton), &Skeleton);
}

#undef LOCTEXT_NAMESPACE
