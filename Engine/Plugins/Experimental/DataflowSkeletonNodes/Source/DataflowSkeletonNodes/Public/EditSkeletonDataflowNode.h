// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Dataflow/DataflowSkeleton.h"
#include "DataflowSkeletonEditNodeBase.h"

#include "EditSkeletonDataflowNode.generated.h"

class UDataflowMesh;

/**
* Adjust the bones of a skeleton
* Only the reference pose of the bones changes, the hierarchy is left untouched
* The edits are kept by bone name and reapplied when the input skeleton changes
*/
USTRUCT(meta = (Experimental))
struct FDataflowEditSkeletonNode : public FDataflowSkeletonEditNodeBase
{
	GENERATED_USTRUCT_BODY()
	DATAFLOW_NODE_DEFINE_INTERNAL(FDataflowEditSkeletonNode,
		"EditSkeleton",
		"Skeleton",
		"Edit Skeleton Bones Joints Reference Pose Bind Pose")

public:
	FDataflowEditSkeletonNode(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid = FGuid::NewGuid());

	//~ Begin FDataflowSkeletonEditNodeBase interface
	virtual bool GetInputSkeleton(UE::Dataflow::FContext& Context, TArray<FName>& OutBoneNames, TArray<int32>& OutParentIndices, TArray<FTransform>& OutLocalPoses) const override;
	//~ End FDataflowSkeletonEditNodeBase interface

private:
	//~ Begin FDataflowSkeletonEditNodeBase interface
	virtual const FDataflowSkeleton* GetOutputSkeleton() const override
	{
		return &Skeleton;
	}
	//~ End FDataflowSkeletonEditNodeBase interface

	/** Skeleton to edit, drawn by the node debug draw */
	UPROPERTY(meta = (DataflowInput, DataflowOutput, DataflowPassthrough = "Skeleton", DataflowIntrinsic, DataflowSkipVisualization))
	FDataflowSkeleton Skeleton;

	/** Optional mesh only used to preview the skeleton in the edit tool, passed through unchanged, its bones are not drawn to avoid showing them twice */
	UPROPERTY(meta = (DataflowInput, DataflowOutput, DataflowPassthrough = "Mesh", DisplayName = "Preview Mesh", DataflowSkipVisualization))
	TObjectPtr<UDataflowMesh> Mesh;

	virtual void Evaluate(UE::Dataflow::FContext& Context, const FDataflowOutput* Out) const override;
};
