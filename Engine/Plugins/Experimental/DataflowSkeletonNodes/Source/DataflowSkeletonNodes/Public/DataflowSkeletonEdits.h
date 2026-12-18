// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Dataflow/DataflowSkeleton.h"
#include "Math/Transform.h"
#include "UObject/NameTypes.h"

#include "DataflowSkeletonEdits.generated.h"

/** Local transform override of a single bone, keyed by bone name */
USTRUCT()
struct FDataflowSkeletonBoneEdit
{
	GENERATED_BODY()

	/** Bone to edit */
	UPROPERTY(EditAnywhere, Category = "Edit")
	FName BoneName;

	/** New local transform of the bone, relative to its parent */
	UPROPERTY(EditAnywhere, Category = "Edit")
	FTransform LocalTransform = FTransform::Identity;

	/** Compensate the direct children that have no edit of their own so they keep their world transform */
	UPROPERTY(EditAnywhere, Category = "Edit")
	bool bChildrenStay = false;
};

/** List of bone edits applied on top of an input skeleton */
USTRUCT()
struct FDataflowSkeletonEdits
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Edit")
	TArray<FDataflowSkeletonBoneEdit> BoneEdits;

	bool IsEmpty() const
	{
		return BoneEdits.IsEmpty();
	}

	/** Find the edit of a bone (nullptr if the bone is not edited), the first one if the bone is listed twice like ApplySkeletonEdits */
	DATAFLOWSKELETONNODES_API const FDataflowSkeletonBoneEdit* FindBoneEdit(FName BoneName) const;
};

namespace UE::Dataflow::Skeleton
{
	/**
	* Apply bone edits to the local poses of a skeleton
	* Parents are processed before their children, and edits of bones missing from the skeleton are skipped and returned in OutMissingBones
	* @param BoneNames			name of each bone
	* @param ParentIndices		parent index of each bone (INDEX_NONE for roots), parents must come before their children
	* @param InOutLocalPoses	local transform of each bone relative to its parent
	*/
	DATAFLOWSKELETONNODES_API void ApplySkeletonEdits(
		TConstArrayView<FName> BoneNames,
		TConstArrayView<int32> ParentIndices,
		TArrayView<FTransform> InOutLocalPoses,
		const FDataflowSkeletonEdits& Edits,
		TArray<FName>& OutMissingBones);

	/** Read the raw bones of a reference skeleton (virtual bones are left out) */
	DATAFLOWSKELETONNODES_API void GetRawBones(
		const FReferenceSkeleton& RefSkeleton,
		TArray<FName>& OutBoneNames,
		TArray<int32>& OutParentIndices,
		TArray<FTransform>& OutLocalPoses);

	/**
	* Check the bones follow the FReferenceSkeleton rules : unique names, a single root at index 0
	* and every other bone parented to a bone before it
	*/
	DATAFLOWSKELETONNODES_API bool IsValidHierarchy(TConstArrayView<FName> BoneNames, TConstArrayView<int32> ParentIndices);

	/** Build a skeleton from its bones, they need to pass IsValidHierarchy */
	DATAFLOWSKELETONNODES_API FDataflowSkeleton MakeDataflowSkeleton(
		TConstArrayView<FName> BoneNames,
		TConstArrayView<int32> ParentIndices,
		TConstArrayView<FTransform> LocalPoses);
}
