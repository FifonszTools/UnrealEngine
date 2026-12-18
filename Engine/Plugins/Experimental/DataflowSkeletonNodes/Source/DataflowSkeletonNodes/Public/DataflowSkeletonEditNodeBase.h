// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Dataflow/DataflowNode.h"
#include "Dataflow/DataflowSkeletalMeshNodes.h"
#include "DataflowSkeletonEdits.h"

#include "DataflowSkeletonEditNodeBase.generated.h"

/**
* Base of the nodes edited by the Edit Skeleton tool
* Each derived node reads its input skeleton from a different source (mesh bone attributes, FDataflowSkeleton)
* and applies the same bone edits on top of it
*/
USTRUCT()
struct FDataflowSkeletonEditNodeBase : public FDataflowNode
{
	GENERATED_USTRUCT_BODY()

public:
	FDataflowSkeletonEditNodeBase()
		: Super()
	{
	}

	FDataflowSkeletonEditNodeBase(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid = FGuid::NewGuid())
		: Super(InParam, InGuid)
	{
	}

	virtual ~FDataflowSkeletonEditNodeBase() = default;

	static FName StaticType()
	{
		return FName("FDataflowSkeletonEditNodeBase");
	}

	virtual bool IsA(FName InType) const override
	{
		return InType.ToString().Equals(StaticType().ToString()) || Super::IsA(InType);
	}

	/**
	* Evaluate the input skeleton, before any edit is applied (used by the edit tool)
	* Bones are ordered parents first
	* @return false if the input has no skeleton
	*/
	virtual bool GetInputSkeleton(UE::Dataflow::FContext& Context, TArray<FName>& OutBoneNames, TArray<int32>& OutParentIndices, TArray<FTransform>& OutLocalPoses) const
	{
		return false;
	}

	const FDataflowSkeletonEdits& GetSkeletonEdits() const
	{
		return SkeletonEdits;
	}

	/** Replace the bone edits, the caller is responsible for the transaction and for invalidating the node */
	void SetSkeletonEdits(const FDataflowSkeletonEdits& InSkeletonEdits)
	{
		SkeletonEdits = InSkeletonEdits;
	}

	/** Delegate to transfer the bone selection of the outliner and the viewport to the tool */
	FDataflowBoneSelectionChangedNotifyDelegate OnBoneSelectionChanged;

protected:
	/** Edited skeleton output, drawn by the node so that its bone selection can be passed on to the tool */
	virtual const FDataflowSkeleton* GetOutputSkeleton() const
	{
		return nullptr;
	}

#if WITH_EDITOR
	virtual bool CanDebugDraw() const override
	{
		return true;
	}
	virtual bool CanDebugDrawViewMode(const FName& ViewModeName) const override
	{
		return true;
	}
	virtual void DebugDraw(UE::Dataflow::FContext& Context,
		IDataflowDebugDrawInterface& DataflowRenderingInterface,
		const FDebugDrawParameters& DebugDrawParameters) const override;
#endif

	/** Bone edits applied on top of the input skeleton, use the Edit Skeleton tool to author them */
	UPROPERTY(EditAnywhere, Category = "Edits", meta = (ShowOnlyInnerProperties))
	FDataflowSkeletonEdits SkeletonEdits;
};
