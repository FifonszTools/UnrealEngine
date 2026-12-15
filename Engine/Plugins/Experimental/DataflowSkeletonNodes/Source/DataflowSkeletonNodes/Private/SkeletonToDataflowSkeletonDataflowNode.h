// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Dataflow/DataflowNode.h"
#include "Dataflow/DataflowSkeleton.h"

#include "SkeletonToDataflowSkeletonDataflowNode.generated.h"

class USkeletalMesh;
class USkeleton;

/**
* Get the reference skeleton of a skeletal mesh or of a skeleton asset
* Prefer the skeletal mesh : a skeleton asset holds the bones of every mesh using it, posed from the first mesh imported
* Virtual bones are not imported
*/
USTRUCT(meta = (Experimental))
struct FSkeletonToDataflowSkeletonDataflowNode : public FDataflowNode
{
	GENERATED_USTRUCT_BODY()
	DATAFLOW_NODE_DEFINE_INTERNAL(FSkeletonToDataflowSkeletonDataflowNode,
		"SkeletonToDataflowSkeleton",
		"Skeleton",
		"Skeleton Skeletal Mesh Reference Skeleton Convert Import")

public:
	FSkeletonToDataflowSkeletonDataflowNode(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid = FGuid::NewGuid());

private:
	/** Skeletal mesh to read the skeleton from, used first when set */
	UPROPERTY(EditAnywhere, Category = "Source", meta = (DataflowInput))
	TObjectPtr<const USkeletalMesh> SkeletalMesh;

	/** Skeleton asset to read the skeleton from, used when no skeletal mesh is set */
	UPROPERTY(EditAnywhere, Category = "Source", meta = (DataflowInput, DisplayName = "Skeleton Asset"))
	TObjectPtr<const USkeleton> SkeletonAsset;

	UPROPERTY(meta = (DataflowOutput))
	FDataflowSkeleton Skeleton;

	virtual void Evaluate(UE::Dataflow::FContext& Context, const FDataflowOutput* Out) const override;
};
