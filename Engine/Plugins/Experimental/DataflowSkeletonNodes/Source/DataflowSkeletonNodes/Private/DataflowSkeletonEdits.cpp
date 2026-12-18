// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataflowSkeletonEdits.h"

#include "Containers/Set.h"
#include "ReferenceSkeleton.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DataflowSkeletonEdits)

const FDataflowSkeletonBoneEdit* FDataflowSkeletonEdits::FindBoneEdit(FName BoneName) const
{
	return BoneEdits.FindByPredicate([BoneName](const FDataflowSkeletonBoneEdit& Edit) { return Edit.BoneName == BoneName; });
}

namespace UE::Dataflow::Skeleton
{
	void ApplySkeletonEdits(
		TConstArrayView<FName> BoneNames,
		TConstArrayView<int32> ParentIndices,
		TArrayView<FTransform> InOutLocalPoses,
		const FDataflowSkeletonEdits& Edits,
		TArray<FName>& OutMissingBones)
	{
		const int32 NumBones = BoneNames.Num();
		if (!ensure(ParentIndices.Num() == NumBones && InOutLocalPoses.Num() == NumBones))
		{
			return;
		}

		// map each bone to its edit, so we can process them in bone order (parents first)
		TArray<int32> BoneToEdit;
		BoneToEdit.Init(INDEX_NONE, NumBones);
		for (int32 EditIndex = 0; EditIndex < Edits.BoneEdits.Num(); ++EditIndex)
		{
			const FName BoneName = Edits.BoneEdits[EditIndex].BoneName;
			const int32 BoneIndex = BoneNames.IndexOfByKey(BoneName);
			if (BoneIndex == INDEX_NONE)
			{
				OutMissingBones.AddUnique(BoneName);
				continue;
			}
			// first edit wins if a bone is listed twice, the same as FindBoneEdit
			if (BoneToEdit[BoneIndex] == INDEX_NONE)
			{
				BoneToEdit[BoneIndex] = EditIndex;
			}
		}

		for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
		{
			if (BoneToEdit[BoneIndex] == INDEX_NONE)
			{
				continue;
			}
			const FDataflowSkeletonBoneEdit& Edit = Edits.BoneEdits[BoneToEdit[BoneIndex]];

			if (Edit.bChildrenStay)
			{
				// children keep their world transform : ChildLocal * OldLocal == NewChildLocal * NewLocal
				const FTransform OldLocal = InOutLocalPoses[BoneIndex];
				for (int32 ChildIndex = BoneIndex + 1; ChildIndex < NumBones; ++ChildIndex)
				{
					if (ParentIndices[ChildIndex] == BoneIndex)
					{
						InOutLocalPoses[ChildIndex] = (InOutLocalPoses[ChildIndex] * OldLocal).GetRelativeTransform(Edit.LocalTransform);
					}
				}
			}

			InOutLocalPoses[BoneIndex] = Edit.LocalTransform;
		}
	}

	void GetRawBones(const FReferenceSkeleton& RefSkeleton, TArray<FName>& OutBoneNames, TArray<int32>& OutParentIndices, TArray<FTransform>& OutLocalPoses)
	{
		const TArray<FMeshBoneInfo>& BoneInfos = RefSkeleton.GetRawRefBoneInfo();
		OutBoneNames.Reset(BoneInfos.Num());
		OutParentIndices.Reset(BoneInfos.Num());
		for (const FMeshBoneInfo& BoneInfo : BoneInfos)
		{
			OutBoneNames.Add(BoneInfo.Name);
			OutParentIndices.Add(BoneInfo.ParentIndex);
		}
		OutLocalPoses = RefSkeleton.GetRawRefBonePose();
	}

	bool IsValidHierarchy(TConstArrayView<FName> BoneNames, TConstArrayView<int32> ParentIndices)
	{
		if (BoneNames.Num() != ParentIndices.Num())
		{
			return false;
		}

		TSet<FName> UniqueNames;
		UniqueNames.Reserve(BoneNames.Num());
		for (int32 BoneIndex = 0; BoneIndex < BoneNames.Num(); ++BoneIndex)
		{
			bool bAlreadyInSet = false;
			UniqueNames.Add(BoneNames[BoneIndex], &bAlreadyInSet);
			if (BoneNames[BoneIndex].IsNone() || bAlreadyInSet)
			{
				return false;
			}

			const int32 ParentIndex = ParentIndices[BoneIndex];
			const bool bValidParent = (BoneIndex == 0) ? (ParentIndex == INDEX_NONE) : (ParentIndex >= 0 && ParentIndex < BoneIndex);
			if (!bValidParent)
			{
				return false;
			}
		}
		return true;
	}

	FDataflowSkeleton MakeDataflowSkeleton(TConstArrayView<FName> BoneNames, TConstArrayView<int32> ParentIndices, TConstArrayView<FTransform> LocalPoses)
	{
		FDataflowSkeleton OutSkeleton;
		{
			// the modifier rebuilds the skeleton on destruction, so it needs to go out of scope before we return
			FReferenceSkeletonModifier Modifier = OutSkeleton.ModifySkeleton();
			for (int32 BoneIndex = 0; BoneIndex < BoneNames.Num(); ++BoneIndex)
			{
				Modifier.Add(FMeshBoneInfo(BoneNames[BoneIndex], BoneNames[BoneIndex].ToString(), ParentIndices[BoneIndex]), LocalPoses[BoneIndex]);
			}
		}
		return OutSkeleton;
	}
}
