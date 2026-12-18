// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditSkeletonDataflowNode.h"

#include "Dataflow/DataflowMesh.h"
#include "ReferenceSkeleton.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EditSkeletonDataflowNode)

#define LOCTEXT_NAMESPACE "EditSkeletonDataflowNode"

FDataflowEditSkeletonNode::FDataflowEditSkeletonNode(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid)
	: FDataflowSkeletonEditNodeBase(InParam, InGuid)
{
	RegisterInputConnection(&Skeleton);
	RegisterInputConnection(&Mesh);
	RegisterOutputConnection(&Skeleton, &Skeleton);
	RegisterOutputConnection(&Mesh, &Mesh);
}

bool FDataflowEditSkeletonNode::GetInputSkeleton(UE::Dataflow::FContext& Context, TArray<FName>& OutBoneNames, TArray<int32>& OutParentIndices, TArray<FTransform>& OutLocalPoses) const
{
	const FDataflowSkeleton& InSkeleton = GetValue(Context, &Skeleton);
	UE::Dataflow::Skeleton::GetRawBones(InSkeleton.GetRefSkeleton(), OutBoneNames, OutParentIndices, OutLocalPoses);
	return !OutBoneNames.IsEmpty();
}

void FDataflowEditSkeletonNode::Evaluate(UE::Dataflow::FContext& Context, const FDataflowOutput* Out) const
{
	if (Out->IsA(&Mesh))
	{
		SafeForwardInput(Context, &Mesh, &Mesh);
		return;
	}

	if (!Out->IsA(&Skeleton))
	{
		return;
	}

	const FDataflowSkeleton& InSkeleton = GetValue(Context, &Skeleton);
	if (SkeletonEdits.IsEmpty())
	{
		SetValue(Context, InSkeleton, &Skeleton);
		return;
	}

	TArray<FName> BoneNames;
	TArray<int32> ParentIndices;
	TArray<FTransform> LocalPoses;
	UE::Dataflow::Skeleton::GetRawBones(InSkeleton.GetRefSkeleton(), BoneNames, ParentIndices, LocalPoses);
	if (BoneNames.IsEmpty())
	{
		Context.Warning(LOCTEXT("NoBones", "The input skeleton has no bones: nothing to edit."), this, Out);
		SetValue(Context, InSkeleton, &Skeleton);
		return;
	}

	TArray<FName> MissingBones;
	UE::Dataflow::Skeleton::ApplySkeletonEdits(BoneNames, ParentIndices, LocalPoses, SkeletonEdits, MissingBones);

	// make sure we report edits that are skipped because their bone is gone upstream, they are kept in the node in case the bone comes back
	if (!MissingBones.IsEmpty())
	{
		const FString MissingList = FString::JoinBy(MissingBones, TEXT(", "), [](const FName BoneName) { return BoneName.ToString(); });
		Context.Warning(FText::Format(LOCTEXT("MissingBones", "Edits skipped as their bones are not in the skeleton: {0}"), FText::FromString(MissingList)), this, Out);
	}

	// only the poses change, so we update a copy of the input to keep everything else as it is
	FDataflowSkeleton OutSkeleton;
	OutSkeleton.Copy(InSkeleton.GetRefSkeleton());
	{
		// the modifier rebuilds the skeleton on destruction, so it needs to go out of scope before SetValue
		FReferenceSkeletonModifier Modifier = OutSkeleton.ModifySkeleton();
		for (int32 BoneIndex = 0; BoneIndex < LocalPoses.Num(); ++BoneIndex)
		{
			Modifier.UpdateRefPoseTransform(BoneIndex, LocalPoses[BoneIndex]);
		}
	}
	SetValue(Context, MoveTemp(OutSkeleton), &Skeleton);
}

#undef LOCTEXT_NAMESPACE
