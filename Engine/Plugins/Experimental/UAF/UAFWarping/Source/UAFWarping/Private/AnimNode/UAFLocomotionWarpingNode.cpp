// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimNode/UAFLocomotionWarpingNode.h"

#include "AnimOps/LocomotionWarpingMath.h"
#include "HAL/PlatformMisc.h"
#include "Math/UnrealMathUtility.h"
#include "Module/UAFMeshTransformComponent.h"
#include "UAF/AnimNodeCore/UAFAnimNode.h"
#include "UAF/AnimNodeCore/UAFAnimNodeUpdate.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"
#include "UAF/AnimNodes/UAFRootTransform.h"
#include "UAF/AnimOps/UAFWarpingAnimOpUtils.h"

#if UAF_TRACE_ENABLED
#include "RewindDebugger/UAFTrace.h"
#endif

UE::UAF::FUAFAnimNodePtr FUAFLocomotionWarpingNodeDesc::CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context) const
{
	return UE::UAF::MakeAnimNode<UE::UAF::FLocomotionWarpingNode>(Context, *this);
}

namespace UE::UAF
{
FLocomotionWarpingNode::FLocomotionWarpingNode(FUAFAnimGraphUpdateContext& Context, const FUAFLocomotionWarpingNodeDesc& InData, const FUAFAnimNodePtr& Child)
	: FUAFModifierAnimNode(Context)
	, Data(InData)
{
	InitializeAs<FLocomotionWarpingNode>(Context);
	InitializeModifier(Context, InData, Child);

	OverlayWeight.Initialize(Context, InData);

	// In Curve mode the weight is only known during evaluation, so the AnimOp reads the attribute off the pose.
	if (OverlayWeight.IsWeightEvaluationOnly())
	{
		WarpingAnimOp.bUseAlphaAttribute = true;
		WarpingAnimOp.AlphaAttributeName = OverlayWeight.GetAlphaAttributeName();
	}

	WarpingAnimOp.SetDebugOwner(this);
	WarpingAnimOp.SharedData = &InData;
	WarpingAnimOp.StrideScaleModifierState.Reinitialize();

	SetPostAnimOp(&WarpingAnimOp);
}

#if UAF_TRACE_ENABLED
FString FLocomotionWarpingNode::GetDebugName() const
{
	static FString NodeName("Locomotion Warping");
	return NodeName;
}

UStruct* FLocomotionWarpingNode::GetDebugStruct() const
{
	return FUAFLocomotionWarpingNodeDesc::StaticStruct();
}
#endif // UAF_TRACE_ENABLED

void FLocomotionWarpingNode::PreUpdate(FUAFAnimGraphUpdateContext& Context)
{
	using namespace LocomotionWarping;

	SCOPED_NAMED_EVENT(UAFLocomotionWarpingNode_PreUpdate, FColor::Red);

	FUAFAssetInstance* VariablesOwner = Context.GetVariablesOwner();
	// World time, unscaled by play rate, since the root motion speed it gives is matched against the trajectory's world speed.
	const float DeltaTime = Context.GetUpdateDeltaTime();
	FUAFLocomotionWarpingAnimOp& AnimOp = WarpingAnimOp;

	AnimOp.DeltaTime = DeltaTime;
	AnimOp.GlobalAlpha = OverlayWeight.Update(Context, Data);

	const FUAFMeshTransformComponent* MeshTransformComponent = GetCachedComponent<FUAFMeshTransformComponent>();
	AnimOp.ComponentTransform = GetMeshTransformWorld(MeshTransformComponent);
	AnimOp.RootBoneTransform = GetRootTransformWorld(Context, MeshTransformComponent);

	// Bound values skip the properties' ClampMin and ClampMax.
	AnimOp.StrideAlpha = FMath::Clamp(Data.StrideAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.StrafeAlpha = FMath::Clamp(Data.StrafeAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.ArcAlpha = FMath::Clamp(Data.ArcAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.PelvisRotationAlpha = FMath::Clamp(Data.PelvisRotationAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.PelvisSwayCorrectionAlpha = FMath::Clamp(Data.PelvisSwayCorrectionAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.StrideShiftAlpha = FMath::Clamp(Data.StrideShiftAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	AnimOp.StrafeInterpSpeed = FMath::Max(Data.StrafeInterpSpeed.GetValue(VariablesOwner), 0.0f);
	AnimOp.MaxDirectionFollowRate = FMath::Max(Data.MaxDirectionFollowRate.GetValue(VariablesOwner), 0.0f);
	AnimOp.LODThreshold = Data.LODThreshold.GetValue(VariablesOwner);
	AnimOp.MinSpeed = FMath::Max(Data.MinSpeed.GetValue(VariablesOwner), 0.0f);

	// The curvature limit divides by the radius.
	AnimOp.MinTurnRadius = FMath::Max(Data.MinTurnRadius.GetValue(VariablesOwner), 10.0f);
	AnimOp.ArcInterpSpeed = FMath::Max(Data.ArcInterpSpeed.GetValue(VariablesOwner), 0.0f);
	AnimOp.ArcFootRotationAlpha = FMath::Clamp(Data.ArcFootRotationAlpha.GetValue(VariablesOwner), 0.0f, 1.0f);
	Data.ArcInsideFootOffset.GetValue(VariablesOwner, AnimOp.ArcInsideFootOffset);
	Data.ArcOutsideFootOffset.GetValue(VariablesOwner, AnimOp.ArcOutsideFootOffset);
	AnimOp.ArcFootOffsetMinSpeed = FMath::Max(Data.ArcFootOffsetMinSpeed.GetValue(VariablesOwner), 0.0f);
	AnimOp.ArcFootOffsetMaxSpeed = FMath::Max(Data.ArcFootOffsetMaxSpeed.GetValue(VariablesOwner), 0.0f);
	AnimOp.ArcFootOffsetInterpSpeed = FMath::Max(Data.ArcFootOffsetInterpSpeed.GetValue(VariablesOwner), 0.0f);

	// A bound normal can be zero, such as from an unset variable, so it falls back silently.
	const FVector WarpPlaneNormal = Data.WarpPlaneNormal.GetValue(VariablesOwner);
	AnimOp.WarpPlaneNormal = WarpPlaneNormal.ContainsNaN() ? FVector::UpVector : WarpPlaneNormal.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	Data.StrideScaleModifier.GetValue(VariablesOwner, AnimOp.StrideScaleModifier);

	// In Curve mode GlobalAlpha holds the full weight that mode reports, which would read as warping at full strength.
	if (!OverlayWeight.IsWeightEvaluationOnly())
	{
		UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "OverlayWeight", AnimOp.GlobalAlpha);
	}

	// A paused update holds the trajectory results, as it holds every other piece of warp state.
	// So does an update where the AnimOp cannot warp, which saves sampling the trajectory.
	if (DeltaTime <= 0.0f || !IsAnyWarpWeighted())
	{
		return;
	}

	Data.Trajectory.GetValue(VariablesOwner, Trajectory);
	AnimOp.bHasTrajectory = Trajectory.Samples.Num() > 1 && Trajectory.Samples.Last().TimeInSeconds - Trajectory.Samples[0].TimeInSeconds > UE_KINDA_SMALL_NUMBER;
	if (!AnimOp.bHasTrajectory)
	{
		AnimOp.TrajectorySpeed = 0.0f;
		AnimOp.TargetCurvature = 0.0f;
		AnimOp.bHasStrafeDirection = false;
		return;
	}

	const FVector Up = AnimOp.ComponentTransform.TransformVectorNoScale(AnimOp.WarpPlaneNormal);

	// The trajectory is in world units and the clip's root motion in the mesh's, so a scaled mesh measures the trajectory in the mesh's units.
	// A non-uniform scale has no single answer, so the largest axis stands for it.
	const double MeshScale = AnimOp.ComponentTransform.GetMaximumAxisScale();
	const double WorldToMesh = MeshScale > UE_SMALL_NUMBER ? 1.0 / MeshScale : 1.0;

	AnimOp.TrajectorySpeed = GetPlanarVelocityAtTime(Trajectory, 0.0f, Up).Size() * WorldToMesh;

	const FVector StrafeVelocity = GetPlanarVelocityAtTime(Trajectory, Data.StrafeSampleTime.GetValue(VariablesOwner), Up);
	if (StrafeVelocity.Size() * WorldToMesh > AnimOp.MinSpeed)
	{
		AnimOp.StrafeDirectionWorld = StrafeVelocity.GetSafeNormal();
		AnimOp.bHasStrafeDirection = true;
	}

	const float WorldCurvature = ComputeCurvature(Trajectory, FMath::Max(Data.ArcSampleTime.GetValue(VariablesOwner), 0.01f), Up, AnimOp.MinSpeed / WorldToMesh);
	AnimOp.TargetCurvature = ApplyMinTurnRadius(WorldCurvature / WorldToMesh, AnimOp.MinTurnRadius);

	UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "TrajectorySpeed", AnimOp.TrajectorySpeed);
#if UAF_TRACE_ENABLED
	// Tracing a struct serializes it even with the channel off.
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(UAFChannel))
	{
		UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "StrafeDirectionWorld", FStructView::Make(AnimOp.StrafeDirectionWorld));
	}
#endif
	UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "TargetCurvature", AnimOp.TargetCurvature);
}

bool FLocomotionWarpingNode::IsAnyWarpWeighted() const
{
	const FUAFLocomotionWarpingAnimOp& AnimOp = WarpingAnimOp;

	// The last evaluation tells whether LOD turned the node off.
	// LOD rarely changes between updates, and a missed update only delays the warps by one.
	if (!LocomotionWarping::IsEnabled() || AnimOp.bWasSkippedLastEvaluation)
	{
		return false;
	}

	// In Curve mode the global alpha is only known during evaluation, so it cannot rule the warps out here.
	if (!OverlayWeight.IsWeightEvaluationOnly() && AnimOp.GlobalAlpha <= 0.0f)
	{
		return false;
	}

	return AnimOp.StrideAlpha > 0.0f || AnimOp.StrafeAlpha > 0.0f || AnimOp.ArcAlpha > 0.0f;
}

bool FLocomotionWarpingNode::IsPredictedConsistencyUsed() const
{
	const FUAFLocomotionWarpingAnimOp& AnimOp = WarpingAnimOp;
	const EUAFLocomotionWarpingConsistencySource Source = Data.ConsistencySource;
	if (Source != EUAFLocomotionWarpingConsistencySource::Predicted && Source != EUAFLocomotionWarpingConsistencySource::Both)
	{
		return false;
	}

	if (!IsAnyWarpWeighted())
	{
		return false;
	}

	return (Data.bConsistencyAffectsStride && AnimOp.StrideAlpha > 0.0f)
		|| (Data.bConsistencyAffectsStrafe && AnimOp.StrafeAlpha > 0.0f)
		|| (Data.bConsistencyAffectsArc && AnimOp.ArcAlpha > 0.0f);
}

void FLocomotionWarpingNode::PostUpdate(FUAFAnimGraphUpdateContext& Context)
{
	using namespace LocomotionWarping;

	SCOPED_NAMED_EVENT(UAFLocomotionWarpingNode_PostUpdate, FColor::Red);

	FUAFAnimNode::PostUpdate(Context);

	FUAFLocomotionWarpingAnimOp& AnimOp = WarpingAnimOp;
	if (!IsPredictedConsistencyUsed())
	{
		AnimOp.PredictedRootMotion.SegmentDeltas.Reset();
		return;
	}

	// A paused update holds the samples, as it holds every other piece of warp state.
	if (Context.GetUpdateDeltaTime() <= 0.0f)
	{
		return;
	}

	// Found again each update, because a transition can change which clip is newest.
	const IUAFRootMotionProvider* RootMotionProvider = nullptr;
	const IUAFAnimNodeTimeline* Timeline = nullptr;
	bool bHasPredictionSource = false;
	if (const FUAFAnimNodePtr& ChildNode = GetChild(); ChildNode.IsValid())
	{
		bHasPredictionSource = Warping::FindPredictionSource(*ChildNode, RootMotionProvider, Timeline);
	}

	// With nothing to predict from, such as a blend space, the samples stay empty and the weight is left to Last Frame if the source includes it.
	const FPredictionWindow Window{ Data.ConsistencyLookBehindTime, Data.ConsistencyLookAheadTime, Data.ConsistencySampleCount };
	if (!bHasPredictionSource || !SamplePredictedRootMotion(*RootMotionProvider, *Timeline, Window, AnimOp.PredictedRootMotion))
	{
		AnimOp.PredictedRootMotion.SegmentDeltas.Reset();
	}

	UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "HasPredictionSource", bHasPredictionSource);
}
}
