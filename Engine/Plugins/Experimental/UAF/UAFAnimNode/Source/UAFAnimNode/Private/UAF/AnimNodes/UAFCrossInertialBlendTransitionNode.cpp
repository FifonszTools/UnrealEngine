// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UAF/AnimNodes/UAFCrossInertialBlendTransitionNode.h"

#include "UAF/AnimNodeCore/UAFAnimNodeSerialization.h"
#include "UAF/AnimNodeCore/UAFAnimNodeUpdate.h"
#include "UAF/AnimNodeCore/UAFMemoryArchive.h"
#include "UAF/AnimNodeCore/UAFNetArchive.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(UAFCrossInertialBlendTransitionNode)

UAF_IMPLEMENT_ANIMNODE_CLONE(UE::UAF::FCrossInertialBlendTransitionNode);

UE::UAF::FUAFAnimNodePtr FUAFCrossInertialBlendTransitionDesc::CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context, UE::UAF::FUAFAnimNodePtr Source, UE::UAF::FUAFAnimNodePtr Target) const
{
	FUAFAssetInstance* VariablesOwner = Context.GetVariablesOwner();
	const float ResolvedDuration = Duration.GetValue(VariablesOwner);
	if (ResolvedDuration <= 0.0f)
	{
		return Target;
	}

	return UE::UAF::MakeAnimNode<UE::UAF::FCrossInertialBlendTransitionNode>(Context, Source, Target, ResolvedDuration, BlendOption, PhaseSync,
		SmoothingTimeScale.GetValue(VariablesOwner));
}

namespace UE::UAF
{
	FCrossInertialBlendTransitionNode::FCrossInertialBlendTransitionNode(
		FUAFAnimGraphUpdateContext& Context,
		FUAFAnimNodePtr InSource,
		FUAFAnimNodePtr InTarget,
		float InDuration,
		EAlphaBlendOption InBlendOption,
		EUAFTimedTransitionPhaseSync InPhaseSync,
		float InSmoothingTimeScale)
		: FUAFTimedTransitionNode(Context, InSource, InTarget, InDuration, InBlendOption, InPhaseSync)
	{
		InitializeAs<FCrossInertialBlendTransitionNode>(Context);

		if (InSource && InTarget && InDuration > 0.0f)
		{
			AnimOps.Get<FilterOp>().SetBlendTime(InDuration);
			AnimOps.Get<FilterOp>().SetSmoothingTime(InSmoothingTimeScale * SmoothingTimePerDuration * InDuration);
			SetUpAnimOps();
		}
	}

	void FCrossInertialBlendTransitionNode::SetUpAnimOps()
	{
		AnimOps.SetDebugOwner(this);
		AnimOps.Get<StoreTargetOp>().SetPoseSnapshot(&TargetPose);
		AnimOps.Get<LoadFilterTargetOp>().SetPoseSnapshot(&TargetPose);
		AnimOps.Get<LoadBlendTargetOp>().SetPoseSnapshot(&TargetPose);
		AnimOps.Get<BlendOp>().SetBlendOption(BlendOption);
		AnimOps.Get<BlendOp>().SetInterpolationAlpha(GetTargetWeight());
		SetPostAnimOp(&AnimOps);
	}

	void FCrossInertialBlendTransitionNode::PreUpdate(FUAFAnimGraphUpdateContext& Context)
	{
		SCOPED_NAMED_EVENT(AnimNode_Update_UAFCrossInertialBlendTransitionNode, FColor::Blue);

		FUAFTimedTransitionNode::PreUpdate(Context);

		if (!IsComplete())
		{
			AnimOps.Get<BlendOp>().SetInterpolationAlpha(GetTargetWeight());
			AnimOps.Get<FilterOp>().Advance(GetTransitionDeltaTime(Context));
		}
	}

	void FCrossInertialBlendTransitionNode::NetSerialize(FUAFNetArchive& NetAr)
	{
		FUAFTimedTransitionNode::NetSerialize(NetAr);

		FUAFMemoryArchive& Ar = NetAr;
		AnimOps.Get<FilterOp>().NetSerialize(Ar);
	}

	void FCrossInertialBlendTransitionNode::PostNetSerialize(FUAFAnimGraphUpdateContext& Context)
	{
		FUAFTimedTransitionNode::PostNetSerialize(Context);

		InitializeAs<FCrossInertialBlendTransitionNode>(Context);

		// A completed transition has already cleared its op and pruned its source.
		if (!IsComplete() && GetSource() && GetTarget())
		{
			SetUpAnimOps();
		}
	}

#if UAF_TRACE_ENABLED
	FString FCrossInertialBlendTransitionNode::GetDebugName() const
	{
		static FString CrossInertialBlendTransitionName("Cross Inertial Blend Transition");
		return CrossInertialBlendTransitionName;
	}

	UStruct* FCrossInertialBlendTransitionNode::GetDebugStruct() const
	{
		return FUAFCrossInertialBlendTransitionDesc::StaticStruct();
	}
#endif
}
