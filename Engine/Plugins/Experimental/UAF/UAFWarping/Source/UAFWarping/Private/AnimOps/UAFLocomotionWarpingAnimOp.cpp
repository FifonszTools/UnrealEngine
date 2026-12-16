// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimOps/UAFLocomotionWarpingAnimOp.h"

#include "AnimNode/UAFLocomotionWarpingNode.h"
#include "Animation/AnimTypes.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "RigVMCore/RigVMDrawInterface.h"
#include "TwoBoneIK.h"
#include "UAF/AnimOpCore/UAFAnimOpValueEvaluator.h"
#include "UAF/AnimOps/UAFWarpingAnimOpUtils.h"
#include "UAF/Attributes/NamedSetSchema.h"
#include "UAF/Attributes/TypedSetSchema.h"
#include "UAF/ValueRuntime/PoseValueBundle.h"
#include "VisualLogger/VisualLogger.h"

#if UAF_TRACE_ENABLED
#include "RewindDebugger/UAFTrace.h"
#endif

namespace UE::UAF::LocomotionWarping::Private
{
static bool bEnabled = true;
static FAutoConsoleVariableRef CVarEnabled(
	TEXT("a.UAF.LocomotionWarping.Enabled"),
	bEnabled,
	TEXT("Enables Locomotion Warping for UAF. False turns every Locomotion Warping node off, as an alpha of 0 would.")
);

#if ENABLE_ANIM_DEBUG
static bool bDebugDrawAll = false;
static FAutoConsoleVariableRef CVarDebugDrawAll(
	TEXT("a.UAF.LocomotionWarping.Debug"),
	bDebugDrawAll,
	TEXT("True will draw Locomotion Warping debug shapes, as if Enable Debug Draw were set on every node.")
);
#endif

struct FLegBones
{
	const FLegSetup* Setup = nullptr;

	// Component space transforms of the incoming pose.
	FTransform InitialThigh = FTransform::Identity;
	FTransform InitialFKFoot = FTransform::Identity;
	FTransform InitialIKFoot = FTransform::Identity;
	float ChainLength = 0.0f;

	// Component space location of the reference pose hip after the strafe turn.
	// Only set when a warp needs it.
	FVector TurnedReferenceHipLocation = FVector::ZeroVector;

	// Component space shift Strafe adds to this leg's stride, after turning it about the root, so it stays centered under the hip.
	FVector StrafeHipShift = FVector::ZeroVector;

	// Which side of the travel direction this leg's hip is on, from -1 (left) to 1 (right), against the center of all the hips.
	// Arc blends between its inside and outside foot offsets by this.
	float ArcLegSide = 0.0f;

	// Component space IK foot target, after each warp in turn and then the reach limit.
	FTransform IKFootTarget = FTransform::Identity;

#if ENABLE_ANIM_DEBUG
	FVector StrideScaleOrigin = FVector::ZeroVector;
	FVector ArcFootOffset = FVector::ZeroVector;
#endif
};

// Turns every child of the root about its own pivot, which leaves the root and its motion untouched.
// Then turns the spine back by the same amount, so the upper body keeps facing forward.
static void ApplyStrafeBodyTurn(TBoundValueMap<FBoneTransformAnimationAttribute>& BoneTransforms, const FTypedSetSchema& BoneSet, const FBoneSetup& Setup, const FVector& Axis,
	float AngleRad)
{
	// Each spine bone turns about the axis as its rotation stood before any turn.
	// Every bone turns about the same axis, so that rotation still gives the right local axis after its ancestors turn.
	TArray<FQuat, TInlineAllocator<16>> SpineRotations;
	for (const FSpineBone& SpineBone : Setup.SpineBones)
	{
		SpineRotations.Add(GetComponentTransform(BoneTransforms, BoneSet, SpineBone.BoneIndex).GetRotation());
	}

	const FTransform RootTransform = BoneTransforms.GetValue(FAttributeSetIndex(0)).Value;
	for (const FAttributeSetIndex& BoneIndex : Setup.RootChildIndices)
	{
		const FQuat ComponentRotation = (BoneTransforms.GetValue(BoneIndex).Value * RootTransform).GetRotation();
		TurnLocalBoneAboutComponentAxis(BoneTransforms, BoneIndex, ComponentRotation, Axis, AngleRad);
	}

	// Child to parent.
	for (int32 SpineIndex = Setup.SpineBones.Num() - 1; SpineIndex >= 0; --SpineIndex)
	{
		const FSpineBone& SpineBone = Setup.SpineBones[SpineIndex];
		if (SpineBone.Weight != 0.0f)
		{
			TurnLocalBoneAboutComponentAxis(BoneTransforms, SpineBone.BoneIndex, SpineRotations[SpineIndex], Axis, -AngleRad * SpineBone.Weight);
		}
	}
}

#if ENABLE_ANIM_DEBUG
// Draws component space shapes both in the viewport, through the system's debug draw interface, and to the Visual Logger.
struct FDebugDrawer
{
	FRigVMDrawInterface* DrawInterface = nullptr;
	const UObject* VLogObject = nullptr;
	FTransform ComponentTransform = FTransform::Identity;
	float Scale = 1.0f;

	bool IsActive() const
	{
		return DrawInterface != nullptr || VLogObject != nullptr;
	}

	void DrawSphere(const FVector& Location, const FColor& Color) const
	{
#if UE_ENABLE_DEBUG_DRAWING
		if (DrawInterface)
		{
			DrawInterface->DrawSphere(ComponentTransform, FTransform(Location), 6.0f * Scale, FLinearColor(Color), 0.0f, 12);
		}
#endif
		if (VLogObject)
		{
			UE_VLOG_SPHERE(VLogObject, "LocomotionWarping", Display, ComponentTransform.TransformPosition(Location), 6.0f * Scale, Color, TEXT(""));
		}
	}

	void DrawLine(const FVector& Start, const FVector& End, const FColor& Color) const
	{
#if UE_ENABLE_DEBUG_DRAWING
		if (DrawInterface)
		{
			DrawInterface->DrawLine(ComponentTransform, Start, End, FLinearColor(Color), 2.0f * Scale);
		}
#endif
		if (VLogObject)
		{
			UE_VLOG_SEGMENT_THICK(VLogObject, "LocomotionWarping", Display, ComponentTransform.TransformPosition(Start), ComponentTransform.TransformPosition(End), Color, 2, TEXT(""));
		}
	}

	void DrawArrow(const FVector& Start, const FVector& End, const FColor& Color) const
	{
#if UE_ENABLE_DEBUG_DRAWING
		if (DrawInterface)
		{
			DrawInterface->DrawLine(ComponentTransform, Start, End, FLinearColor(Color), 2.0f * Scale);
			DrawInterface->DrawPoint(ComponentTransform, End, 6.0f * Scale, FLinearColor(Color));
		}
#endif
		if (VLogObject)
		{
			UE_VLOG_ARROW(VLogObject, "LocomotionWarping", Display, ComponentTransform.TransformPosition(Start), ComponentTransform.TransformPosition(End), Color, TEXT(""));
		}
	}
};
#endif // ENABLE_ANIM_DEBUG
}

namespace UE::UAF::LocomotionWarping
{
bool IsEnabled()
{
	return Private::bEnabled;
}
}

FUAFLocomotionWarpingAnimOp::FUAFLocomotionWarpingAnimOp()
	: FUAFAnimOp(1, 1)
{
	InitializeAs<FUAFLocomotionWarpingAnimOp>();
}

void FUAFLocomotionWarpingAnimOp::ResetWarpState()
{
	ResetPoseWarpState();

	PelvisIKFootSolver.PelvisAdjustmentInterp.Reset();

	ConsistencyWeight = 1.0f;
	ConsistencyTargetWeight = 1.0f;
	ResetLastFrameConsistency();
}

void FUAFLocomotionWarpingAnimOp::ResetPoseWarpState()
{
	StrideScaleModifierState.Reinitialize();
	StrideScale = 1.0f;

	StrafeAngleRad = 0.0f;
	StrafeTargetAngleRad = 0.0f;
	bHasStrafeTarget = false;
	bWasStrafeTargetMeasured = false;

	Curvature = 0.0f;
	ArcOffsetAmount = 0.0f;

	bHasWarpState = false;
}

void FUAFLocomotionWarpingAnimOp::RefreshPelvisSolverSettings()
{
	// The desc's spring is uninitialized, so its first update takes the stiffness and damping from the desc as well.
	const FVector SpringPosition = PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition();
	const FVector SpringVelocity = PelvisIKFootSolver.PelvisAdjustmentInterp.GetVelocity();
	PelvisIKFootSolver = SharedData->PelvisIKFootSolver;
	PelvisIKFootSolver.PelvisAdjustmentInterp.SetPosition(SpringPosition);
	PelvisIKFootSolver.PelvisAdjustmentInterp.SetVelocity(SpringVelocity);
}

void FUAFLocomotionWarpingAnimOp::UpdateStrafeAngle(const FTransform& RootMotionDelta, const FQuat& RootRotation, bool bHasRootMotionSpeed)
{
	using namespace UE::UAF::LocomotionWarping;

	const FVector RootMotionTranslation = FVector::VectorPlaneProject(RootMotionDelta.GetTranslation(), RootMotionWarpPlaneNormal);

	// Under the speed threshold, or with no direction of travel yet, relax to 0.
	// The jump eases in below.
	float TargetAngleRad = 0.0f;
	bool bIsTargetMeasured = false;
	// The strafe direction goes into component space, then into the root's space, where the clip's root motion is.
	const FVector MoveDirection = FVector::VectorPlaneProject(RootRotation.UnrotateVector(RootBoneTransform.InverseTransformVectorNoScale(StrafeDirectionWorld)), RootMotionWarpPlaneNormal).GetSafeNormal();
	if (bHasRootMotionSpeed && bHasStrafeDirection && !MoveDirection.IsNearlyZero())
	{
		bIsTargetMeasured = true;

		// Hold the previous direction if this update's root motion has none.
		StrafeRootMotionDirection = RootMotionTranslation.GetSafeNormal(UE_SMALL_NUMBER, StrafeRootMotionDirection);
		TargetAngleRad = SignedAngleRadBetweenNormals(StrafeRootMotionDirection, MoveDirection, RootMotionWarpPlaneNormal);

		// Motion Matching can briefly pick a clip far from the movement direction, such as a forward clip while moving backward.
		// Warping by the full angle would twist the lower body, so measure against the reversed clip direction instead.
		// The root motion turns by the same small angle as the pose, so it moves with the clip's feet rather than along the trajectory until the clip changes.
		if (SharedData->ReverseClipAboveAngle > 0.0f && FMath::Abs(FMath::RadiansToDegrees(TargetAngleRad)) > SharedData->ReverseClipAboveAngle)
		{
			TargetAngleRad = FMath::UnwindRadians(TargetAngleRad + UE_PI);
			StrafeRootMotionDirection = -StrafeRootMotionDirection;
		}
	}

	const float MaxStrafeAngleRad = FMath::DegreesToRadians(SharedData->MaxStrafeAngle);
	if (StrafeInterpSpeed > 0.0f)
	{
		if (bHasStrafeTarget)
		{
			// The character turning, by a spin or the clip's own root motion turn, turns the travel direction against the root the other way.
			// That part of the target's change is followed directly, so turning never reaches the interpolation.
			float TurnDeltaRad = 0.0f;
			if (bIsTargetMeasured && bWasStrafeTargetMeasured)
			{
				TurnDeltaRad = (RootBoneTransform.GetRotation().Inverse() * StrafePreviousRootRotation).GetTwistAngle(WarpPlaneNormal);
			}

			// The rest is the travel direction turning in the world, or the clip's direction changing.
			// It is followed while no faster than Max Direction Follow Rate, so gradual turns and arcs do not lag.
			// A faster change eases in whole at Strafe Interp Speed.
			// Wall hits, clip switches, a reversed clip direction and dropping under Min Speed are all faster changes.
			// Following only the part under the threshold would still snap the angle by up to Max Direction Follow Rate times the delta time each update.
			// At low frame rates that is most of a wall hit.
			// When the root and the travel direction turn together, as on a teleport, the target barely moves, so that small change is followed whole.
			const float MaxFollowRad = FMath::DegreesToRadians(MaxDirectionFollowRate) * DeltaTime;
			const float TargetDeltaRad = FMath::UnwindRadians(TargetAngleRad - StrafeTargetAngleRad);
			const float RestDeltaRad = FMath::UnwindRadians(TargetDeltaRad - TurnDeltaRad);
			const bool bFollowWholeChange = FMath::Abs(RestDeltaRad) <= MaxFollowRad || FMath::Abs(TargetDeltaRad) <= MaxFollowRad;
			const float FollowRad = bFollowWholeChange ? TargetDeltaRad : TurnDeltaRad;
			StrafeAngleRad = FMath::UnwindRadians(StrafeAngleRad + FollowRad);
		}

		// Ease along the short way round, so a target that crosses 180 degrees does not swing the long way.
		const float RemainingRad = FMath::UnwindRadians(TargetAngleRad - StrafeAngleRad);
		const float EaseRad = FMath::FInterpTo(0.0f, RemainingRad, DeltaTime, StrafeInterpSpeed);
		StrafeAngleRad = FMath::UnwindRadians(StrafeAngleRad + EaseRad);
	}
	else
	{
		StrafeAngleRad = TargetAngleRad;
	}
	StrafeAngleRad = FMath::Clamp(StrafeAngleRad, -MaxStrafeAngleRad, MaxStrafeAngleRad);

	StrafeTargetAngleRad = TargetAngleRad;
	bHasStrafeTarget = true;
	bWasStrafeTargetMeasured = bIsTargetMeasured;
	StrafePreviousRootRotation = RootBoneTransform.GetRotation();
}

void FUAFLocomotionWarpingAnimOp::ResetLastFrameConsistency()
{
	bHasLastRootMotion = false;
	LastFrameRates = UE::UAF::LocomotionWarping::FRootMotionRates();
}

float FUAFLocomotionWarpingAnimOp::UpdateConsistencyWeight(const TOptional<FTransform>& RootMotionDelta)
{
	using namespace UE::UAF::LocomotionWarping;

	const EUAFLocomotionWarpingConsistencySource Source = SharedData->ConsistencySource;
	if (Source == EUAFLocomotionWarpingConsistencySource::Disabled)
	{
		ConsistencyWeight = 1.0f;
		ConsistencyTargetWeight = 1.0f;
		ResetLastFrameConsistency();
		return ConsistencyWeight;
	}

	// A paused update has no root motion to compare, so it holds the weight.
	if (DeltaTime <= 0.0f)
	{
		return ConsistencyWeight;
	}

	float TargetWeight = 1.0f;

	if (Source == EUAFLocomotionWarpingConsistencySource::LastFrame || Source == EUAFLocomotionWarpingConsistencySource::Both)
	{
		if (RootMotionDelta.IsSet())
		{
			// Each velocity stays in the root's space at the start of its own update, so the root turning between updates is not a change of direction.
			const FVector RootMotionVelocity = RootMotionDelta->GetTranslation() / DeltaTime;
			// With no previous update the velocity is compared with itself, which counts only this update's turn.
			const FVector& PreviousVelocity = bHasLastRootMotion ? LastRootMotionVelocity : RootMotionVelocity;
			const float RootYawDeltaRad = RootMotionDelta->GetRotation().GetTwistAngle(RootMotionWarpPlaneNormal);
			LastFrameRates = MeasureRootMotionRates(PreviousVelocity, RootMotionVelocity, RootYawDeltaRad, DeltaTime, MinSpeed, RootMotionWarpPlaneNormal);
			TargetWeight = FMath::Min(TargetWeight, ComputeConsistencyWeight(*SharedData, LastFrameRates));
			LastRootMotionVelocity = RootMotionVelocity;
			bHasLastRootMotion = true;
		}
		else
		{
			ResetLastFrameConsistency();
		}
	}

	if (Source == EUAFLocomotionWarpingConsistencySource::Predicted || Source == EUAFLocomotionWarpingConsistencySource::Both)
	{
		PredictedRates = MeasurePredictedRootMotionRates(PredictedRootMotion, MinSpeed, RootMotionWarpPlaneNormal);
		PredictedConsistencyWeight = PredictedRootMotion.SegmentDeltas.IsEmpty() ? 1.0f : ComputeConsistencyWeight(*SharedData, PredictedRates);
		TargetWeight = FMath::Min(TargetWeight, PredictedConsistencyWeight);
	}

	const float BlendTime = TargetWeight < ConsistencyWeight ? SharedData->ConsistencyBlendOutTime : SharedData->ConsistencyBlendInTime;
	ConsistencyWeight = BlendTime > 0.0f ? FMath::FInterpConstantTo(ConsistencyWeight, TargetWeight, DeltaTime, 1.0f / BlendTime) : TargetWeight;
	ConsistencyTargetWeight = TargetWeight;
	return ConsistencyWeight;
}

float FUAFLocomotionWarpingAnimOp::UpdateWarpState(const FTransform& RootMotionDelta, const FQuat& RootRotation)
{
	const FVector RootMotionTranslation = RootMotionDelta.GetTranslation();
	// Measured across the warp plane, as the trajectory speed it is compared with is.
	const float RootMotionSpeed = FVector::VectorPlaneProject(RootMotionTranslation, RootMotionWarpPlaneNormal).Size() / DeltaTime;
	const bool bHasRootMotionSpeed = RootMotionSpeed > MinSpeed && !FMath::IsNearlyZero(RootMotionSpeed);

	const FVector ComponentRootMotionTranslation = RootRotation.RotateVector(RootMotionTranslation);
	StrideDirection = FVector::VectorPlaneProject(ComponentRootMotionTranslation, WarpPlaneNormal).GetSafeNormal(UE_SMALL_NUMBER, StrideDirection);

	// The ratio of the character's speed to the clip's.
	// Under the threshold, snap to no adjustment, which the modifier blends if it interpolates.
	const bool bHasStrideRatio = bHasRootMotionSpeed && bHasTrajectory;
	const float RawStrideScale = bHasStrideRatio ? TrajectorySpeed / RootMotionSpeed : 1.0f;
	// No adjustment needs no clamp, whose range can leave out 1.
	FInputClampConstants EffectiveStrideScaleModifier = StrideScaleModifier;
	EffectiveStrideScaleModifier.bClampResult &= bHasStrideRatio;
	StrideScale = StrideScaleModifierState.ApplyTo(EffectiveStrideScaleModifier, RawStrideScale, DeltaTime);
	if (!ensureMsgf(FMath::IsFinite(StrideScale), TEXT("FUAFLocomotionWarpingAnimOp stride scale is non-finite (%f). Falling back to 1."), StrideScale))
	{
		StrideScale = 1.0f;
		StrideScaleModifierState.Reinitialize();
	}

	UpdateStrafeAngle(RootMotionDelta, RootRotation, bHasRootMotionSpeed);

	// The curvature is measured over a wider window than the speed, so a stopping character can still carry the turn of its moving samples.
	const bool bHasTrajectorySpeed = TrajectorySpeed > MinSpeed;
	const float CurvatureGoal = (bHasRootMotionSpeed && bHasTrajectorySpeed) ? TargetCurvature : 0.0f;
	Curvature = ArcInterpSpeed > 0.0f ? FMath::FInterpTo(Curvature, CurvatureGoal, DeltaTime, ArcInterpSpeed) : CurvatureGoal;
	if (!ensureMsgf(FMath::IsFinite(Curvature), TEXT("FUAFLocomotionWarpingAnimOp curvature is non-finite (%f). Falling back to straight."), Curvature))
	{
		Curvature = 0.0f;
	}

	// The foot offsets blend on their own, from the curvature's goal rather than the interpolated curvature, so their speed alone sets how they settle.
	// Their goal is the turn's tightness against Min Turn Radius, which the goal never exceeds, times the speed.
	const float SpeedRange = ArcFootOffsetMaxSpeed - ArcFootOffsetMinSpeed;
	const float SpeedAmount = SpeedRange > UE_KINDA_SMALL_NUMBER
		? FMath::Clamp((TrajectorySpeed - ArcFootOffsetMinSpeed) / SpeedRange, 0.0f, 1.0f)
		: (TrajectorySpeed > ArcFootOffsetMinSpeed ? 1.0f : 0.0f);
	const float ArcOffsetGoal = FMath::Clamp(CurvatureGoal * MinTurnRadius, -1.0f, 1.0f) * SpeedAmount;
	ArcOffsetAmount = ArcFootOffsetInterpSpeed > 0.0f ? FMath::FInterpTo(ArcOffsetAmount, ArcOffsetGoal, DeltaTime, ArcFootOffsetInterpSpeed) : ArcOffsetGoal;
	if (!ensureMsgf(FMath::IsFinite(ArcOffsetAmount), TEXT("FUAFLocomotionWarpingAnimOp arc offset amount is non-finite (%f). Falling back to 0."), ArcOffsetAmount))
	{
		ArcOffsetAmount = 0.0f;
	}

	return RootMotionSpeed;
}

bool FUAFLocomotionWarpingAnimOp::RefreshBoneSetup(const UE::UAF::FTypedSetSchema& BoneSet, const UE::UAF::TBoundValueMap<FBoneTransformAnimationAttribute>* ReferencePose)
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarping;

	FBoneSetup& Setup = BoneSetup;

	// The names are compared each evaluation, so an edit to the desc's bones rebuilds the setup.
	bool bIsCurrent = Setup.BoneSet == &BoneSet
		&& Setup.ReferencePose == ReferencePose
		&& Setup.PelvisBone == SharedData->PelvisBone
		&& Setup.IKFootRootBone == SharedData->IKFootRootBone
		&& Setup.SpineBoneNames == SharedData->SpineBones
		&& Setup.LegBoneNames.Num() == SharedData->Legs.Num() * 4;
	for (int32 LegIndex = 0; bIsCurrent && LegIndex < SharedData->Legs.Num(); ++LegIndex)
	{
		const FUAFLocomotionWarpingLeg& LegDefinition = SharedData->Legs[LegIndex];
		const FName* LegBoneNames = &Setup.LegBoneNames[LegIndex * 4];
		bIsCurrent = LegBoneNames[0] == LegDefinition.ThighBone
			&& LegBoneNames[1] == LegDefinition.CalfBone
			&& LegBoneNames[2] == LegDefinition.FKFootBone
			&& LegBoneNames[3] == LegDefinition.IKFootBone;
	}
	if (bIsCurrent)
	{
		return Setup.IsValid();
	}

	Setup = FBoneSetup();
	Setup.BoneSet = &BoneSet;
	Setup.ReferencePose = ReferencePose;
	Setup.PelvisBone = SharedData->PelvisBone;
	Setup.IKFootRootBone = SharedData->IKFootRootBone;
	Setup.SpineBoneNames = SharedData->SpineBones;

	// A named set can leave out the root or a bone between, and a bone whose parents stop short of the root has no component transform to walk to.
	// Such a bone counts as missing, so the warps that need it stay off.
	const FAttributeSetIndex RootBoneIndex(0);
	const bool bHasRoot = BoneSet.Num() > 0 && BoneSet.GetBindingIndex(RootBoneIndex).IsRootBone();
	const auto FindBoneWithParents = [&BoneSet, &RootBoneIndex, bHasRoot](FName BoneName)
	{
		const FAttributeSetIndex BoneIndex = BoneSet.FindIndex(BoneName);
		for (FAttributeSetIndex AncestorIndex = BoneIndex; bHasRoot && AncestorIndex.IsValid(); AncestorIndex = BoneSet.GetParentIndex(AncestorIndex))
		{
			if (AncestorIndex == RootBoneIndex)
			{
				return BoneIndex;
			}
		}
		return FAttributeSetIndex();
	};

	Setup.PelvisIndex = FindBoneWithParents(SharedData->PelvisBone);
	Setup.IKFootRootIndex = FindBoneWithParents(SharedData->IKFootRootBone);

	for (int32 LegIndex = 0; LegIndex < SharedData->Legs.Num(); ++LegIndex)
	{
		const FUAFLocomotionWarpingLeg& LegDefinition = SharedData->Legs[LegIndex];
		Setup.LegBoneNames.Add(LegDefinition.ThighBone);
		Setup.LegBoneNames.Add(LegDefinition.CalfBone);
		Setup.LegBoneNames.Add(LegDefinition.FKFootBone);
		Setup.LegBoneNames.Add(LegDefinition.IKFootBone);

		FLegSetup Leg;
		Leg.ThighIndex = FindBoneWithParents(LegDefinition.ThighBone);
		Leg.CalfIndex = FindBoneWithParents(LegDefinition.CalfBone);
		Leg.FKFootIndex = FindBoneWithParents(LegDefinition.FKFootBone);
		Leg.IKFootIndex = FindBoneWithParents(LegDefinition.IKFootBone);
		if (!Leg.ThighIndex.IsValid() || !Leg.CalfIndex.IsValid() || !Leg.FKFootIndex.IsValid() || !Leg.IKFootIndex.IsValid())
		{
			continue;
		}

		Leg.StrafePivotIndex = FindRootChildAncestor(Leg.ThighIndex, BoneSet);
		Leg.LegIndex = LegIndex;
		if (ReferencePose)
		{
			Leg.ReferenceHipLocation = GetComponentTransform(*ReferencePose, BoneSet, Leg.ThighIndex).GetLocation();
			if (Leg.StrafePivotIndex.IsValid())
			{
				Leg.ReferencePivotLocation = GetComponentTransform(*ReferencePose, BoneSet, Leg.StrafePivotIndex).GetLocation();
			}
		}
		Setup.Legs.Add(Leg);
	}

	for (FAttributeSetIndex BoneIndex(1); bHasRoot && BoneIndex < BoneSet.Num(); ++BoneIndex)
	{
		if (BoneSet.GetParentIndex(BoneIndex) == RootBoneIndex)
		{
			Setup.RootChildIndices.Add(BoneIndex);
		}
	}

	TArray<FName, TInlineAllocator<16>> SpineBoneNames;
	for (const FName SpineBoneName : SharedData->SpineBones)
	{
		if (FindBoneWithParents(SpineBoneName).IsValid())
		{
			SpineBoneNames.Add(SpineBoneName);
		}
	}
	InitializeSpineBones(Setup.SpineBones, SpineBoneNames, BoneSet);
	return Setup.IsValid();
}

void FUAFLocomotionWarpingAnimOp::EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator)
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarping::Private;

	SCOPED_NAMED_EVENT(AnimOp_LocomotionWarping, FColor::Blue);

#if UAF_TRACE_ENABLED
	// Tracing a struct serializes it even with the channel off.
	const bool bTraceStructs = UE_TRACE_CHANNELEXPR_IS_ENABLED(UAFChannel);
#endif

	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DeltaTime", DeltaTime);
#if UAF_TRACE_ENABLED
	if (bTraceStructs)
	{
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ComponentTransform", FStructView::Make(ComponentTransform));
	}
#endif

	check(SharedData != nullptr);

	// While the node is off the pose is the clip's, so every piece of warp state restarts from there.
	// Otherwise the first update back would resume from before the gap, such as easing the strafe angle from a direction long gone.
	bWasSkippedLastEvaluation = !bEnabled || (LODThreshold != INDEX_NONE && Evaluator.GetCurrentLOD() > LODThreshold);
	if (bWasSkippedLastEvaluation)
	{
		ResetWarpState();

		// The node does not sample the trajectory for the first update back, so drop the samples from before the gap rather than warp toward them.
		bHasTrajectory = false;
		TrajectorySpeed = 0.0f;
		TargetCurvature = 0.0f;
		bHasStrafeDirection = false;
		return;
	}

	FPoseValueBundleCoWRef* InputRef = Evaluator.GetEvaluationStack().PeekMutable();
	check(InputRef != nullptr);

	// Read through the const pose until the first write, so an update that warps nothing forces no copy-on-write.
	const FPoseValueBundle& InputPose = InputRef->Get();
	if (InputPose.IsEmpty())
	{
		ResetWarpState();
		return;
	}

	const float EffectiveGlobalAlpha = bUseAlphaAttribute ? Warping::ReadAlphaAttribute(InputPose, AlphaAttributeName) : GlobalAlpha;

	// The root motion is in the root's space, so it is measured and warped around the warp plane normal as the root sees it.
	// The root has no parent, so its local transform is its component space one.
	const TBoundValueMap<FBoneTransformAnimationAttribute>* InputBoneTransforms = InputPose.FindBoneTransforms();
	FQuat RootRotation = FQuat::Identity;
	// A named set can leave the root out, and then its first bone is not the root.
	if (InputBoneTransforms && InputBoneTransforms->GetTypedSet().Num() > 0 && InputBoneTransforms->GetTypedSet().GetBindingIndex(FAttributeSetIndex(0)).IsRootBone())
	{
		RootRotation = InputBoneTransforms->GetValue(FAttributeSetIndex(0)).Value.GetRotation().GetNormalized();
	}
	RootMotionWarpPlaneNormal = RootRotation.UnrotateVector(WarpPlaneNormal);
#if UAF_TRACE_ENABLED
	if (bTraceStructs)
	{
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "WarpPlaneNormal", FStructView::Make(WarpPlaneNormal));
	}
#endif

	// The root motion arriving here, before this node warps it, so every measure is of the clips and their blend.
	const TOptional<FTransform> IncomingRootMotion = Warping::FindRootMotionDelta(InputPose);

	// Measured before the weights can rule the pose out, so the previous update's root motion is always this update's predecessor.
	const float EffectiveConsistencyWeight = UpdateConsistencyWeight(IncomingRootMotion);
	const float StrideWeight = EffectiveGlobalAlpha * StrideAlpha * (SharedData->bConsistencyAffectsStride ? EffectiveConsistencyWeight : 1.0f);
	const float StrafeWeight = EffectiveGlobalAlpha * StrafeAlpha * (SharedData->bConsistencyAffectsStrafe ? EffectiveConsistencyWeight : 1.0f);
	const float ArcWeight = EffectiveGlobalAlpha * ArcAlpha * (SharedData->bConsistencyAffectsArc ? EffectiveConsistencyWeight : 1.0f);

	if (SharedData->ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled)
	{
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ConsistencyWeight", EffectiveConsistencyWeight);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ConsistencyTargetWeight", ConsistencyTargetWeight);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "PredictedConsistencyWeight", PredictedConsistencyWeight);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "LastFrameDirectionChangeRate", LastFrameRates.DirectionChangeDegreesPerSecond);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "LastFrameSpeedChangeRate", LastFrameRates.SpeedChangeFractionPerSecond);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "LastFrameRootYawRate", LastFrameRates.RootYawDegreesPerSecond);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "PredictedDirectionChangeRate", PredictedRates.DirectionChangeDegreesPerSecond);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "PredictedSpeedChangeRate", PredictedRates.SpeedChangeFractionPerSecond);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "PredictedRootYawRate", PredictedRates.RootYawDegreesPerSecond);
	}

	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "GlobalAlpha", EffectiveGlobalAlpha);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrideWeight", StrideWeight);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrafeWeight", StrafeWeight);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ArcWeight", ArcWeight);

	// With no warp weight left there is nothing to do, unless the pelvis spring is still settling back from the last warp.
	// Skipping its solve then would snap the pelvis to the animated position, so the pose runs through with neutral warps instead.
	const bool bIsPelvisSettling = !PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition().IsNearlyZero(UE_KINDA_SMALL_NUMBER);
	if (!FAnimWeight::IsRelevant(StrideWeight) && !FAnimWeight::IsRelevant(StrafeWeight) && !FAnimWeight::IsRelevant(ArcWeight) && !bIsPelvisSettling)
	{
		ResetPoseWarpState();
		PelvisIKFootSolver.PelvisAdjustmentInterp.Reset();
		return;
	}

	// A paused update has no root motion to measure, so it reuses the last warp and warps the pose again.
	const bool bIsPaused = DeltaTime <= 0.0f;
	if (bIsPaused && !bHasWarpState)
	{
		return;
	}

	// Every warp measures the clip's motion from the root motion, and every warp writes it back.
	// Without it nothing warps, so the warps restart from the clip once it returns.
	if (!bIsPaused && !IncomingRootMotion.IsSet())
	{
		ResetPoseWarpState();
		PelvisIKFootSolver.PelvisAdjustmentInterp.Reset();
		return;
	}

	// A bone the desc names is missing from this pose, so nothing warps until it returns, and then the warps restart from the clip.
	const TBoundValueMap<FBoneTransformAnimationAttribute>* ReferenceBoneTransforms = Evaluator.GetActiveNamedSet().GetDefaultAttributeValues().FindBoneTransforms();
	if (!InputBoneTransforms || !RefreshBoneSetup(InputBoneTransforms->GetTypedSet(), ReferenceBoneTransforms))
	{
		ResetWarpState();
		return;
	}
	const FBoneSetup& Setup = BoneSetup;
	const FTypedSetSchema& BoneSet = InputBoneTransforms->GetTypedSet();

	float RootMotionSpeed = 0.0f;
	if (!bIsPaused)
	{
		RootMotionSpeed = UpdateWarpState(IncomingRootMotion.GetValue(), RootRotation);
	}

	// Each alpha scales its warp, rather than blending its result with the input pose, so pose and root motion stay in step.
	// The interpolated state stays unscaled, so a partial alpha does not compound from one update to the next.
	// The root motion takes the strafe target rather than the eased angle, as the engine Strafe Warping node does.
	const float StrideScaleEffective = 1.0f + (StrideScale - 1.0f) * StrideWeight;
	const float StrafeAngleEffectiveRad = StrafeAngleRad * StrafeWeight;
	const float StrafeRootMotionAngleRad = StrafeTargetAngleRad * StrafeWeight;
	const float CurvatureEffective = Curvature * ArcWeight;
	const float ArcOffsetAmountEffective = ArcOffsetAmount * ArcWeight;

	FTransform WarpedRootMotion = FTransform::Identity;
	bool bRootMotionChanged = false;
	if (!bIsPaused)
	{
		WarpedRootMotion = IncomingRootMotion.GetValue();

		// Stride is measured across the warp plane, so the clip's motion along the normal keeps its length.
		const FVector IncomingTranslation = WarpedRootMotion.GetTranslation();
		const FVector NormalTranslation = RootMotionWarpPlaneNormal * (IncomingTranslation | RootMotionWarpPlaneNormal);
		FVector RootMotionTranslation = NormalTranslation + (IncomingTranslation - NormalTranslation) * StrideScaleEffective;
		RootMotionTranslation = FQuat(RootMotionWarpPlaneNormal, StrafeRootMotionAngleRad).RotateVector(RootMotionTranslation);

		// Arc bends along the motion that leaves Stride and Strafe.
		ArcDirection = FVector::VectorPlaneProject(RootMotionTranslation, RootMotionWarpPlaneNormal).GetSafeNormal(UE_SMALL_NUMBER, ArcDirection);

		const bool bWarpsArcRootMotion = SharedData->bWarpArcRootMotion && FMath::Abs(CurvatureEffective) > UE_KINDA_SMALL_NUMBER;
		if (bWarpsArcRootMotion)
		{
			// Follow the circle for this update's distance, and turn the root with it so the next update continues along the circle.
			const FVector Right = RootMotionWarpPlaneNormal ^ ArcDirection;
			const float Height = RootMotionTranslation | RootMotionWarpPlaneNormal;
			const float Distance = FVector::VectorPlaneProject(RootMotionTranslation, RootMotionWarpPlaneNormal).Size();
			const float TurnRadius = 1.0f / CurvatureEffective;
			const float TurnAngleRad = Distance * CurvatureEffective;
			const float HalfSin = FMath::Sin(0.5f * TurnAngleRad);
			RootMotionTranslation = ArcDirection * (TurnRadius * FMath::Sin(TurnAngleRad)) + Right * (2.0f * TurnRadius * HalfSin * HalfSin) + RootMotionWarpPlaneNormal * Height;
			WarpedRootMotion.SetRotation((FQuat(RootMotionWarpPlaneNormal, TurnAngleRad) * WarpedRootMotion.GetRotation()).GetNormalized());
		}

		WarpedRootMotion.SetTranslation(RootMotionTranslation);
		bRootMotionChanged = StrideScaleEffective != 1.0f || StrafeRootMotionAngleRad != 0.0f || bWarpsArcRootMotion;
	}

	bHasWarpState = true;

	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "RootMotionSpeed", RootMotionSpeed);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrideScale", StrideScaleEffective);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrafeAngle", FMath::RadiansToDegrees(StrafeAngleEffectiveRad));
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrafeTargetAngle", FMath::RadiansToDegrees(StrafeTargetAngleRad));
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "Curvature", CurvatureEffective);
#if UAF_TRACE_ENABLED
	if (bTraceStructs)
	{
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "StrideDirection", FStructView::Make(StrideDirection));
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ArcDirection", FStructView::Make(ArcDirection));
	}
#endif

	const bool bHasStride = !FMath::IsNearlyEqual(StrideScaleEffective, 1.0f, UE_KINDA_SMALL_NUMBER);
	const bool bHasStrafe = !FMath::IsNearlyZero(StrafeAngleEffectiveRad, UE_KINDA_SMALL_NUMBER);
	const bool bHasArc = FMath::Abs(CurvatureEffective) > UE_KINDA_SMALL_NUMBER;

	// The foot offsets can outlast the bend while they blend out, so they are tested on their own.
	const float ArcOffsetWeight = FMath::Abs(ArcOffsetAmountEffective);
	const float ArcTurnSign = FMath::Sign(ArcOffsetAmountEffective);
	const bool bHasArcFootOffsets = ArcOffsetWeight > UE_KINDA_SMALL_NUMBER && (!ArcInsideFootOffset.IsNearlyZero() || !ArcOutsideFootOffset.IsNearlyZero());
	const bool bNeedsArcLegSides = bHasArcFootOffsets && !ArcInsideFootOffset.Equals(ArcOutsideFootOffset);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "ArcOffsetAmount", ArcOffsetAmountEffective);

	if (!bHasStride && !bHasStrafe && !bHasArc && !bHasArcFootOffsets && !bIsPelvisSettling)
	{
		if (bRootMotionChanged)
		{
			Warping::SetRootMotionDelta(InputRef->GetMutable(), WarpedRootMotion);
		}
		return;
	}

	// The warps read only a few component space transforms, so each is walked from the local pose instead of converting the whole pose.
	const FTransform IKFootRootTransform = GetComponentTransform(*InputBoneTransforms, BoneSet, Setup.IKFootRootIndex);
	const FVector IKFootRootLocation = IKFootRootTransform.GetLocation();
	const FTransform InitialPelvisTransform = GetComponentTransform(*InputBoneTransforms, BoneSet, Setup.PelvisIndex);

	// The body takes a share of the strafe angle, turning about its own pivots.
	// The strides take the full angle, as in the engine Strafe Warping node.
	// The feet turn their share about the component origin.
	// Then they ride the IK foot root as the body's share turns it.
	const float StrafeBodyAngleRad = StrafeAngleEffectiveRad * PelvisRotationAlpha;
	const FQuat StrafeBodyRotation(WarpPlaneNormal, StrafeBodyAngleRad);
	const FQuat StrafeFeetRotation(WarpPlaneNormal, StrafeAngleEffectiveRad - StrafeBodyAngleRad);
	const auto TurnStrideAboutRoot = [&StrafeFeetRotation, &StrafeBodyRotation, &IKFootRootLocation](const FVector& Location)
	{
		return IKFootRootLocation + StrafeBodyRotation.RotateVector(StrafeFeetRotation.RotateVector(Location) - IKFootRootLocation);
	};

	// Turning about the root leaves each stride off its hip, because the hip turns only the body's share, about the pelvis.
	// Each stride shifts by the difference along the travel direction.
	// The shift leaves out the part across the travel direction.
	// The hips draw together across the travel direction as the pelvis lags the strides, and moving the feet in under them would narrow the stance.
	// Turning about the root already keeps the clip's stance width.
	// The shift is measured on the reference pose, so it holds still while the animated hips sway and planted feet do not slide.
	// The pelvis's position turns with the strides by Pelvis Sway Correction Alpha, so the reference pelvis does too.
	const FVector StrafedTravelDirection = FQuat(WarpPlaneNormal, StrafeAngleEffectiveRad).RotateVector(
		FVector::VectorPlaneProject(RootRotation.RotateVector(StrafeRootMotionDirection), WarpPlaneNormal)).GetSafeNormal();
	const bool bHasStrafeHipShift = bHasStrafe && StrideShiftAlpha > 0.0f && !StrafedTravelDirection.IsNearlyZero();

	// The arc lives in the warp plane: forward along the movement, right across it, around a center on the right for positive curvature.
	const FVector ArcForward = FVector::VectorPlaneProject(RootRotation.RotateVector(ArcDirection), WarpPlaneNormal).GetSafeNormal();
	const FVector ArcRight = WarpPlaneNormal ^ ArcForward;
	const float SignedTurnRadius = bHasArc ? 1.0f / CurvatureEffective : 0.0f;

	TArray<FLegBones, TInlineAllocator<4>> Legs;
	for (const FLegSetup& LegSetup : Setup.Legs)
	{
		Legs.AddDefaulted_GetRef().Setup = &LegSetup;
	}

	if ((bHasStrafeHipShift || bNeedsArcLegSides) && Setup.ReferencePose != nullptr)
	{
		FVector ReferenceHipCenter = FVector::ZeroVector;
		for (FLegBones& Leg : Legs)
		{
			const FLegSetup& LegSetup = *Leg.Setup;
			Leg.TurnedReferenceHipLocation = LegSetup.ReferenceHipLocation;
			if (LegSetup.StrafePivotIndex.IsValid())
			{
				const FVector MovedReferencePivotLocation = FMath::Lerp(LegSetup.ReferencePivotLocation, TurnStrideAboutRoot(LegSetup.ReferencePivotLocation), PelvisSwayCorrectionAlpha);
				Leg.TurnedReferenceHipLocation = MovedReferencePivotLocation + StrafeBodyRotation.RotateVector(LegSetup.ReferenceHipLocation - LegSetup.ReferencePivotLocation);
			}
			ReferenceHipCenter += Leg.TurnedReferenceHipLocation;

			if (bHasStrafeHipShift)
			{
				const FVector HipOffset = Leg.TurnedReferenceHipLocation - TurnStrideAboutRoot(LegSetup.ReferenceHipLocation);
				Leg.StrafeHipShift = StrafedTravelDirection * ((HipOffset | StrafedTravelDirection) * StrideShiftAlpha);
			}
		}

		// Measured from the center of the hips rather than the pelvis bone, which may sit ahead of or behind them and would shorten every leg's side.
		// A leg is inside or outside by its hip, so a foot that crosses the root's path keeps its side.
		if (bNeedsArcLegSides)
		{
			ReferenceHipCenter /= static_cast<float>(Legs.Num());
			for (FLegBones& Leg : Legs)
			{
				Leg.ArcLegSide = FVector::VectorPlaneProject(Leg.TurnedReferenceHipLocation - ReferenceHipCenter, WarpPlaneNormal).GetSafeNormal() | ArcRight;
			}
		}
	}

	for (FLegBones& Leg : Legs)
	{
		const FLegSetup& LegSetup = *Leg.Setup;
		Leg.InitialThigh = GetComponentTransformBelow(*InputBoneTransforms, BoneSet, LegSetup.ThighIndex, Setup.PelvisIndex, InitialPelvisTransform);
		const FTransform InitialCalf = GetComponentTransformBelow(*InputBoneTransforms, BoneSet, LegSetup.CalfIndex, LegSetup.ThighIndex, Leg.InitialThigh);
		Leg.InitialFKFoot = GetComponentTransformBelow(*InputBoneTransforms, BoneSet, LegSetup.FKFootIndex, LegSetup.CalfIndex, InitialCalf);
		Leg.InitialIKFoot = GetComponentTransformBelow(*InputBoneTransforms, BoneSet, LegSetup.IKFootIndex, Setup.IKFootRootIndex, IKFootRootTransform);
		const FVector CalfLocation = InitialCalf.GetLocation();
		Leg.ChainLength = FVector::Dist(Leg.InitialThigh.GetLocation(), CalfLocation) + FVector::Dist(CalfLocation, Leg.InitialFKFoot.GetLocation());

		FVector FootLocation = Leg.InitialIKFoot.GetLocation();
		FQuat FootRotation = Leg.InitialIKFoot.GetRotation();

		if (bHasStride)
		{
			// Drop the thigh onto the warp plane through the foot, then take the point on the plane through it normal to the stride direction.
			// The foot scales away from that point along a line in the warp plane.
			const FVector StridePlaneOrigin = FVector::PointPlaneProject(Leg.InitialThigh.GetLocation(), FootLocation, WarpPlaneNormal);
			const FVector ScaleOrigin = FVector::PointPlaneProject(FootLocation, StridePlaneOrigin, StrideDirection);
			FootLocation = ScaleOrigin + (FootLocation - ScaleOrigin) * StrideScaleEffective;
#if ENABLE_ANIM_DEBUG
			Leg.StrideScaleOrigin = ScaleOrigin;
#endif
		}

		if (bHasStrafe)
		{
			// The foot itself only yaws by the body's share, as in the engine Strafe Warping node.
			FootLocation = TurnStrideAboutRoot(FootLocation) + Leg.StrafeHipShift;
			FootRotation = StrafeBodyRotation * FootRotation;
		}

		if (bHasArcFootOffsets && !ArcForward.IsNearlyZero())
		{
			// From 0 for a leg wholly on the outside of the turn to 1 for one wholly on the inside.
			// The offsets scale with the turn's amount, so the side flipping as the turn changes direction does not pop.
			// They apply before the bend, so each offset foot follows its own circle.
			const float InsideAlpha = 0.5f * (Leg.ArcLegSide * ArcTurnSign + 1.0f);
			const FVector2D ArcFootOffset = FMath::Lerp(ArcOutsideFootOffset, ArcInsideFootOffset, InsideAlpha) * ArcOffsetWeight;
			const FVector ArcFootOffsetVector = ArcForward * ArcFootOffset.X - ArcRight * (ArcTurnSign * ArcFootOffset.Y);
			FootLocation += ArcFootOffsetVector;
#if ENABLE_ANIM_DEBUG
			Leg.ArcFootOffset = ArcFootOffsetVector;
#endif
		}

		if (bHasArc && !ArcForward.IsNearlyZero())
		{
			// Distance along the movement becomes distance along the circle through the IK foot root.
			// A foot on the outside of the turn lands on a bigger circle and covers more ground.
			const FVector Offset = FootLocation - IKFootRootLocation;
			const float AlongDistance = Offset | ArcForward;
			const float SideDistance = Offset | ArcRight;
			const float HeightDistance = Offset | WarpPlaneNormal;

			// A foot at or past the turn center has no circle to follow.
			const float FootCircleRadius = SignedTurnRadius - SideDistance;
			if (FootCircleRadius * SignedTurnRadius > 0.0f)
			{
				const float ArcAngleRad = AlongDistance / SignedTurnRadius;
				const float BentAlong = FootCircleRadius * FMath::Sin(ArcAngleRad);

				// R - (R - Side) cos, rearranged so a huge radius does not cancel away the foot's side offset in float.
				const float HalfSin = FMath::Sin(0.5f * ArcAngleRad);
				const float BentSide = SideDistance * FMath::Cos(ArcAngleRad) + 2.0f * SignedTurnRadius * HalfSin * HalfSin;
				FootLocation = IKFootRootLocation + ArcForward * BentAlong + ArcRight * BentSide + WarpPlaneNormal * HeightDistance;
				FootRotation = FQuat(WarpPlaneNormal, ArcAngleRad * ArcFootRotationAlpha) * FootRotation;
#if ENABLE_ANIM_DEBUG
				Leg.ArcFootOffset = FQuat(WarpPlaneNormal, ArcAngleRad).RotateVector(Leg.ArcFootOffset);
#endif
			}
		}

		// A non-finite bone or bound offset upstream leaves this update unwarped rather than writing it into the pose.
		if (!ensureMsgf(!FootLocation.ContainsNaN(), TEXT("FUAFLocomotionWarpingAnimOp IK foot target is non-finite. Leaving the pose unwarped.")))
		{
			return;
		}
		Leg.IKFootTarget = FTransform(FootRotation.GetNormalized(), FootLocation, Leg.InitialIKFoot.GetScale3D());
	}

	// Carry the pelvis's position around the root with the strides, so the clip's sway, bob and lean follow the travel direction instead of the clip's.
	// This runs even when the body takes none of the angle, because the strides still turn.
	TArray<TPair<FAttributeSetIndex, FVector>, TInlineAllocator<2>> MovedPivots;
	if (bHasStrafe && PelvisSwayCorrectionAlpha > 0.0f)
	{
		for (const FLegBones& Leg : Legs)
		{
			const FAttributeSetIndex PivotIndex = Leg.Setup->StrafePivotIndex;
			if (PivotIndex.IsValid() && !MovedPivots.ContainsByPredicate([PivotIndex](const TPair<FAttributeSetIndex, FVector>& MovedPivot) { return MovedPivot.Key == PivotIndex; }))
			{
				MovedPivots.Emplace(PivotIndex, GetComponentTransform(*InputBoneTransforms, BoneSet, PivotIndex).GetLocation());
			}
		}
	}

	FPoseValueBundle& ValueBundle = InputRef->GetMutable();
	if (bRootMotionChanged)
	{
		Warping::SetRootMotionDelta(ValueBundle, WarpedRootMotion);
	}
	TBoundValueMap<FBoneTransformAnimationAttribute>& BoneTransforms = *ValueBundle.FindBoneTransforms();

	if (bHasStrafe && !FMath::IsNearlyZero(StrafeBodyAngleRad, UE_KINDA_SMALL_NUMBER))
	{
		ApplyStrafeBodyTurn(BoneTransforms, BoneSet, Setup, WarpPlaneNormal, StrafeBodyAngleRad);
	}

	if (!MovedPivots.IsEmpty())
	{
		// The pivots are children of the root, which no warp moves.
		const FAttributeSetIndex RootBoneIndex(0);
		const FTransform RootComponentTransform = BoneTransforms.GetValue(RootBoneIndex).Value;
		for (const TPair<FAttributeSetIndex, FVector>& MovedPivot : MovedPivots)
		{
			FTransform PivotTransform = GetComponentTransformBelow(BoneTransforms, BoneSet, MovedPivot.Key, RootBoneIndex, RootComponentTransform);
			PivotTransform.SetLocation(FMath::Lerp(MovedPivot.Value, TurnStrideAboutRoot(MovedPivot.Value), PelvisSwayCorrectionAlpha));
			SetComponentTransformUnder(BoneTransforms, BoneSet, MovedPivot.Key, PivotTransform, RootBoneIndex, RootComponentTransform);
		}
	}

	// Leg reach, one pass for all three warps.
	// First move the pelvis so each IK foot target keeps its animated distance from its hip.
	// It moves only along the Warp Plane Normal, so it drops toward the feet rather than leaning toward them.
	// Measuring from the pelvis center instead misses stretch that turns the feet around the hips, as Strafe does.
	// The solver measures from the pelvis, and the hips move rigidly with it, so each target is shifted by its hip's offset from the pelvis.
	// Distances are from the incoming pose, so an unwarped pose leaves the pelvis where it is.
	FTransform PelvisTransform = GetComponentTransform(BoneTransforms, BoneSet, Setup.PelvisIndex);
	const FVector InitialPelvisLocation = InitialPelvisTransform.GetLocation();
	{
		TArray<float, TInlineAllocator<4>> FootDistancesToHip;
		TArray<FVector, TInlineAllocator<4>> ShiftedFootTargetLocations;
		for (const FLegBones& Leg : Legs)
		{
			const FVector HipLocation = GetComponentTransformBelow(BoneTransforms, BoneSet, Leg.Setup->ThighIndex, Setup.PelvisIndex, PelvisTransform).GetLocation();
			const FVector HipOffsetFromPelvis = HipLocation - PelvisTransform.GetLocation();
			FootDistancesToHip.Add(FVector::Dist(Leg.InitialIKFoot.GetLocation(), Leg.InitialThigh.GetLocation()));
			ShiftedFootTargetLocations.Add(Leg.IKFootTarget.GetLocation() - HipOffsetFromPelvis);
		}
		RefreshPelvisSolverSettings();
		const FVector SolvedPelvisLocation = SolvePelvisAlongAxis(PelvisIKFootSolver, PelvisTransform.GetLocation(), WarpPlaneNormal, FootDistancesToHip, ShiftedFootTargetLocations, DeltaTime);
		if (ensureMsgf(!SolvedPelvisLocation.ContainsNaN(), TEXT("FUAFLocomotionWarpingAnimOp pelvis location is non-finite. Leaving the pelvis where it is.")))
		{
			PelvisTransform.SetLocation(SolvedPelvisLocation);
		}
	}
	SetComponentTransform(BoneTransforms, BoneSet, Setup.PelvisIndex, PelvisTransform);

	if (LastKneeDirections.Num() != SharedData->Legs.Num())
	{
		LastKneeDirections.SetNumZeroed(SharedData->Legs.Num());
	}

	// The strafe turn and the pelvis move can both move the IK foot root.
	const FTransform CurrentIKFootRootTransform = GetComponentTransform(BoneTransforms, BoneSet, Setup.IKFootRootIndex);

	const bool bSolveInternalIK = SharedData->IKMode == EUAFLocomotionWarpingIKMode::Internal;
	for (FLegBones& Leg : Legs)
	{
		const FLegSetup& LegSetup = *Leg.Setup;

		// The leg as it now stands, after the strafe turn and the pelvis move.
		// Each bone is found from the one above it, so the chain is walked to the root only once.
		FTransform ThighTransform = GetComponentTransformBelow(BoneTransforms, BoneSet, LegSetup.ThighIndex, Setup.PelvisIndex, PelvisTransform);
		FTransform CalfTransform = GetComponentTransformBelow(BoneTransforms, BoneSet, LegSetup.CalfIndex, LegSetup.ThighIndex, ThighTransform);
		FTransform FKFootTransform = GetComponentTransformBelow(BoneTransforms, BoneSet, LegSetup.FKFootIndex, LegSetup.CalfIndex, CalfTransform);
		const FVector ThighLocation = ThighTransform.GetLocation();

		// The FK foot keeps its animated offset from the IK foot.
		FTransform FKFootTarget = Leg.InitialFKFoot.GetRelativeTransform(Leg.InitialIKFoot) * Leg.IKFootTarget;

		// Ease the reach in before the leg runs out of length, then move the IK foot target by the same amount.
		const FVector ThighToTarget = FKFootTarget.GetLocation() - ThighLocation;
		const float TargetDistance = ThighToTarget.Size();
		const float AnimatedLength = FVector::Dist(Leg.InitialFKFoot.GetLocation(), Leg.InitialThigh.GetLocation());
		const float LimitedDistance = SoftLimitReach(TargetDistance, AnimatedLength, Leg.ChainLength * SharedData->MaxLegExtension, SharedData->SoftLimitDistance);
		if (LimitedDistance < TargetDistance && TargetDistance > UE_KINDA_SMALL_NUMBER)
		{
			const FVector Correction = ThighToTarget * (LimitedDistance / TargetDistance - 1.0f);
			FKFootTarget.AddToTranslation(Correction);
			Leg.IKFootTarget.AddToTranslation(Correction);
		}

		if (bSolveInternalIK)
		{
			// Bend the knee in the plane it is animated in.
			// Only a fully straight leg has no plane, and then the last one found is reused.
			const FVector ThighToFoot = (FKFootTransform.GetLocation() - ThighLocation).GetSafeNormal();
			FVector KneeDirection = FVector::VectorPlaneProject(CalfTransform.GetLocation() - ThighLocation, ThighToFoot);
			if (KneeDirection.SizeSquared() > FMath::Square(0.1f))
			{
				KneeDirection.Normalize();
				LastKneeDirections[LegSetup.LegIndex] = KneeDirection;
			}
			else if (!LastKneeDirections[LegSetup.LegIndex].IsNearlyZero())
			{
				KneeDirection = LastKneeDirections[LegSetup.LegIndex];
			}
			else
			{
				KneeDirection = StrideDirection;
			}
			const FVector JointTarget = CalfTransform.GetLocation() + KneeDirection * Leg.ChainLength;

			AnimationCore::SolveTwoBoneIK(ThighTransform, CalfTransform, FKFootTransform, JointTarget, FKFootTarget.GetLocation(), false, 0.0, 0.0);
			FKFootTransform.SetRotation(FKFootTarget.GetRotation());

			SetComponentTransformUnder(BoneTransforms, BoneSet, LegSetup.ThighIndex, ThighTransform, Setup.PelvisIndex, PelvisTransform);
			SetComponentTransformUnder(BoneTransforms, BoneSet, LegSetup.CalfIndex, CalfTransform, LegSetup.ThighIndex, ThighTransform);
			SetComponentTransformUnder(BoneTransforms, BoneSet, LegSetup.FKFootIndex, FKFootTransform, LegSetup.CalfIndex, CalfTransform);
		}
		else
		{
			// Turn the thigh toward the target so a later IK starts close and keeps the leg's shape.
			const FVector InitialDirection = (FKFootTransform.GetLocation() - ThighLocation).GetSafeNormal();
			const FVector TargetDirection = (FKFootTarget.GetLocation() - ThighLocation).GetSafeNormal();
			ThighTransform.SetRotation(FQuat::FindBetweenNormals(InitialDirection, TargetDirection) * ThighTransform.GetRotation());
			SetComponentTransformUnder(BoneTransforms, BoneSet, LegSetup.ThighIndex, ThighTransform, Setup.PelvisIndex, PelvisTransform);
		}

		SetComponentTransformUnder(BoneTransforms, BoneSet, LegSetup.IKFootIndex, Leg.IKFootTarget, Setup.IKFootRootIndex, CurrentIKFootRootTransform);
	}

#if ENABLE_ANIM_DEBUG
	FDebugDrawer DebugDrawer;
	if (SharedData->bEnableDebugDraw || bDebugDrawAll)
	{
#if UE_ENABLE_DEBUG_DRAWING
		DebugDrawer.DrawInterface = Evaluator.GetDebugDrawInterface();
#endif
#if ENABLE_VISUAL_LOG
		DebugDrawer.VLogObject = FVisualLogger::IsRecording() ? Evaluator.GetHostObject() : nullptr;
#endif
		DebugDrawer.ComponentTransform = ComponentTransform;
		DebugDrawer.Scale = SharedData->DebugDrawScale;
	}

	if (DebugDrawer.IsActive())
	{
		const float Scale = DebugDrawer.Scale;
		DebugDrawer.DrawArrow(IKFootRootLocation, IKFootRootLocation + WarpPlaneNormal * 25.0f * Scale, FColor::Blue);
		DebugDrawer.DrawArrow(InitialPelvisLocation, InitialPelvisLocation + StrideDirection * StrideScaleEffective * 100.0f * Scale, FColor::Red);
		DebugDrawer.DrawArrow(IKFootRootLocation, IKFootRootLocation + ArcForward * 60.0f * Scale, FColor::Orange);
		if (bHasStrafeDirection)
		{
			const FVector StrafeDirection = ComponentTransform.InverseTransformVectorNoScale(StrafeDirectionWorld);
			DebugDrawer.DrawArrow(IKFootRootLocation, IKFootRootLocation + StrafeDirection * 80.0f * Scale, FColor::Yellow);
		}
		if (bHasArc)
		{
			const FVector TurnCenter = IKFootRootLocation + ArcRight * SignedTurnRadius;
			DebugDrawer.DrawSphere(TurnCenter, FColor::Purple);
			DebugDrawer.DrawLine(IKFootRootLocation, TurnCenter, FColor::Purple);
		}
		DebugDrawer.DrawSphere(InitialPelvisLocation, FColor::Red);
		for (const TPair<FAttributeSetIndex, FVector>& MovedPivot : MovedPivots)
		{
			// From where the clip puts the pelvis to where the strafe turn carries it, before the pull-down.
			DebugDrawer.DrawLine(MovedPivot.Value, FMath::Lerp(MovedPivot.Value, TurnStrideAboutRoot(MovedPivot.Value), PelvisSwayCorrectionAlpha), FColor::Orange);
		}
		DebugDrawer.DrawSphere(PelvisTransform.GetLocation(), FColor::Blue);
		for (const FLegBones& Leg : Legs)
		{
			if (bHasStride)
			{
				DebugDrawer.DrawSphere(Leg.StrideScaleOrigin, FColor::Yellow);
			}
			if (bHasStrafeHipShift)
			{
				// The reference pose hip after the strafe turn, dropped to the foot's height, so the line shows the foot's offset from it on the floor.
				// Over a stride it should swing evenly either side of the hip.
				const FVector HipOnFloor = FVector::PointPlaneProject(Leg.TurnedReferenceHipLocation, Leg.IKFootTarget.GetLocation(), WarpPlaneNormal);
				DebugDrawer.DrawSphere(Leg.TurnedReferenceHipLocation, FColor::Cyan);
				DebugDrawer.DrawLine(Leg.TurnedReferenceHipLocation, HipOnFloor, FColor::Cyan);
				DebugDrawer.DrawLine(HipOnFloor, Leg.IKFootTarget.GetLocation(), FColor::Cyan);
			}
			if (!Leg.ArcFootOffset.IsNearlyZero())
			{
				// The arc foot offset, turned with the foot onto the arc, drawn to end at the final target.
				DebugDrawer.DrawArrow(Leg.IKFootTarget.GetLocation() - Leg.ArcFootOffset, Leg.IKFootTarget.GetLocation(), FColor::Magenta);
			}
			DebugDrawer.DrawSphere(Leg.InitialIKFoot.GetLocation(), FColor::Red);
			DebugDrawer.DrawLine(Leg.InitialIKFoot.GetLocation(), Leg.IKFootTarget.GetLocation(), FColor::White);
			DebugDrawer.DrawSphere(Leg.IKFootTarget.GetLocation(), FColor::Green);
		}

		if (DebugDrawer.VLogObject)
		{
			UE_VLOG(DebugDrawer.VLogObject, "LocomotionWarping", Display,
				TEXT("Alpha: %.2f, Consistency: %.2f, Stride: %.3f (x%.2f), Strafe: %.1f deg (target %.1f, x%.2f), Arc: %.0f cm radius (x%.2f), Arc Offsets: %.2f, Speed: %.1f, Root Motion Speed: %.1f"),
				EffectiveGlobalAlpha, EffectiveConsistencyWeight, StrideScaleEffective, StrideWeight, FMath::RadiansToDegrees(StrafeAngleEffectiveRad), FMath::RadiansToDegrees(StrafeTargetAngleRad), StrafeWeight,
				SignedTurnRadius, ArcWeight, ArcOffsetAmountEffective, TrajectorySpeed, RootMotionSpeed);
		}
	}
#endif // ENABLE_ANIM_DEBUG
}
