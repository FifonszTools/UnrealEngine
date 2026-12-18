// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataflowSkeletonEditNodeBase.h"

#include "Dataflow/DataflowDebugDrawInterface.h"
#include "Dataflow/DataflowInputOutput.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DataflowSkeletonEditNodeBase)

#if WITH_EDITOR

void FDataflowSkeletonEditNodeBase::DebugDraw(UE::Dataflow::FContext& Context,
	IDataflowDebugDrawInterface& DataflowRenderingInterface,
	const FDebugDrawParameters& DebugDrawParameters) const
{
	const FDataflowSkeleton* OutputSkeleton = GetOutputSkeleton();
	const FDataflowOutput* Output = OutputSkeleton ? FindOutput(OutputSkeleton) : nullptr;
	if (!Output)
	{
		return;
	}

	static const FDataflowSkeleton EmptySkeleton;
	const FReferenceSkeleton& ReferenceSkeleton = Output->ReadValue<FDataflowSkeleton>(Context, EmptySkeleton).GetRefSkeleton();
	if (ReferenceSkeleton.GetNum() == 0)
	{
		return;
	}

	TRefCountPtr<FDataflowDebugDrawSkeletonObject> SkeletonObject = MakeDebugDrawObject<FDataflowDebugDrawSkeletonObject>(
		DataflowRenderingInterface.ModifyDataflowElements(), ReferenceSkeleton);

	DataflowRenderingInterface.DrawObject(TRefCountPtr<IDataflowDebugDrawObject>(SkeletonObject));

	// the skeleton object detects the selection changes of its bone elements (outliner, viewport) when drawing
	// the skeleton object queues its broadcast to the game thread, so make sure the node has not been deleted in the meantime
	SkeletonObject->OnBoneSelectionChanged.AddLambda([this, WeakThis = AsWeak()](const TArray<FName>& BoneNames)
	{
		if (const TSharedPtr<const FDataflowNode, ESPMode::ThreadSafe> PinnedThis = WeakThis.Pin())
		{
			OnBoneSelectionChanged.Broadcast(BoneNames);
		}
	});
}

#endif
