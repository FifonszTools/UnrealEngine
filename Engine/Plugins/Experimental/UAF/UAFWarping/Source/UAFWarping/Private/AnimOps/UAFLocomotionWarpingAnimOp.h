// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/InputScaleBias.h"
#include "AnimOps/LocomotionWarpingMath.h"
#include "BoneControllers/BoneControllerSolvers.h"
#include "Containers/Array.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "UAF/AnimOpCore/UAFAnimOp.h"
#include "UObject/NameTypes.h"

#include "UAFLocomotionWarpingAnimOp.generated.h"

struct FUAFLocomotionWarpingNodeDesc;

namespace UE::UAF::LocomotionWarping
{
/** Whether the a.UAF.LocomotionWarping.Enabled console variable lets the node warp. */
[[nodiscard]] bool IsEnabled();

/** The bones of one leg in a pose's bone set, with its reference pose hip. */
struct FLegSetup
{
	FAttributeSetIndex ThighIndex;
	FAttributeSetIndex CalfIndex;
	FAttributeSetIndex FKFootIndex;
	FAttributeSetIndex IKFootIndex;

	// The direct child of the root above the thigh, usually the pelvis.
	// Strafe turns the body about this bone's pivot, which carries the hip around it.
	// Invalid when the thigh has no such ancestor, and then the hip does not turn.
	FAttributeSetIndex StrafePivotIndex;

	// Index into the desc's Legs.
	int32 LegIndex = INDEX_NONE;

	// Component space locations of the thigh and the strafe pivot in the reference pose.
	FVector ReferenceHipLocation = FVector::ZeroVector;
	FVector ReferencePivotLocation = FVector::ZeroVector;
};

/**
 * Bone indices and reference pose data that stay fixed for one bone set and one set of bone names in the desc.
 * Rebuilt when either changes, so an edit to the desc applies on the next evaluation.
 */
struct FBoneSetup
{
	const FTypedSetSchema* BoneSet = nullptr;
	const TBoundValueMap<FBoneTransformAnimationAttribute>* ReferencePose = nullptr;

	// The desc's bone names the setup was built from, four per leg.
	FName PelvisBone;
	FName IKFootRootBone;
	TArray<FName> LegBoneNames;
	TArray<FName> SpineBoneNames;

	FAttributeSetIndex PelvisIndex;
	FAttributeSetIndex IKFootRootIndex;

	// The legs whose four bones are all in the bone set, each with its parents up to the root.
	TArray<FLegSetup, TInlineAllocator<4>> Legs;

	TArray<FAttributeSetIndex, TInlineAllocator<8>> RootChildIndices;
	TArray<FSpineBone, TInlineAllocator<16>> SpineBones;

	/** Whether the pelvis, the IK foot root and at least one leg are in the bone set, each with its parents up to the root. */
	[[nodiscard]] bool IsValid() const
	{
		return PelvisIndex.IsValid() && IKFootRootIndex.IsValid() && !Legs.IsEmpty();
	}
};
}

/**
 * Runs Stride, Strafe and Arc warping in that order on one component space pose.
 * Then the shared leg reach pass keeps the legs from over extending, and the legs are solved here or left to a later node.
 * The node fills the update inputs below in PreUpdate.
 * The rest is state carried between evaluations.
 */
USTRUCT()
struct FUAFLocomotionWarpingAnimOp : public UE::UAF::FUAFAnimOp
{
	GENERATED_BODY()
	UAF_DECLARE_ANIMOP(FUAFLocomotionWarpingAnimOp)

	FUAFLocomotionWarpingAnimOp();

	// FUAFAnimOp impl
	virtual void EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator) override;

	/**
	 * Advances the strafe angle toward the angle between the clip's root motion and the strafe direction, around RootMotionWarpPlaneNormal.
	 * The character's own turning is followed directly.
	 * Other changes are followed while slower than MaxDirectionFollowRate, and eased at StrafeInterpSpeed when faster.
	 * RootRotation is the root bone's component space rotation, which takes the strafe direction into the root motion's space.
	 */
	void UpdateStrafeAngle(const FTransform& RootMotionDelta, const FQuat& RootRotation, bool bHasRootMotionSpeed);

	/**
	 * The node's desc, which outlives this AnimOp.
	 * Set by the node before the first evaluation.
	 */
	const FUAFLocomotionWarpingNodeDesc* SharedData = nullptr;

	// Update inputs.

	float DeltaTime = 0.0f;

	/**
	 * World transform of the mesh.
	 * The pose's component space is relative to it.
	 */
	FTransform ComponentTransform = FTransform::Identity;

	/**
	 * World transform of the root, which Strafe measures the strafe direction against.
	 * This is Offset Root Bone's simulated root when one is above this node.
	 */
	FTransform RootBoneTransform = FTransform::Identity;

	float GlobalAlpha = 1.0f;
	bool bUseAlphaAttribute = false;
	FName AlphaAttributeName;

	float StrideAlpha = 1.0f;
	float StrafeAlpha = 1.0f;
	float ArcAlpha = 1.0f;

	float PelvisRotationAlpha = 0.5f;
	float PelvisSwayCorrectionAlpha = 1.0f;
	float StrideShiftAlpha = 1.0f;
	float StrafeInterpSpeed = 10.0f;
	float MaxDirectionFollowRate = 720.0f;

	int32 LODThreshold = INDEX_NONE;
	float MinSpeed = 10.0f;

	/**
	 * Component space normal of the plane the warps work in.
	 * The node normalizes it.
	 */
	FVector WarpPlaneNormal = FVector::UpVector;

	FInputClampConstants StrideScaleModifier;
	float MinTurnRadius = 100.0f;
	float ArcInterpSpeed = 10.0f;
	float ArcFootRotationAlpha = 1.0f;
	FVector2D ArcInsideFootOffset = FVector2D::ZeroVector;
	FVector2D ArcOutsideFootOffset = FVector2D::ZeroVector;
	float ArcFootOffsetMinSpeed = 0.0f;
	float ArcFootOffsetMaxSpeed = 500.0f;
	float ArcFootOffsetInterpSpeed = 4.0f;

	// Derived from the trajectory during PreUpdate.

	/**
	 * Whether the trajectory spans enough time to measure a velocity.
	 * Without one, the warps relax instead of reading a speed of 0.
	 */
	bool bHasTrajectory = false;

	/** Ground speed of the character at the current trajectory sample. */
	float TrajectorySpeed = 0.0f;

	/** World space direction Strafe turns the feet toward, held while the trajectory is too slow to give one. */
	FVector StrafeDirectionWorld = FVector::ZeroVector;
	bool bHasStrafeDirection = false;

	/**
	 * Signed curvature of the trajectory around the current sample, no tighter than the min turn radius.
	 * This is 1 / turn radius in cm, positive turning right.
	 */
	float TargetCurvature = 0.0f;

	/**
	 * The playing clip's root motion over the prediction window, sampled during PostUpdate.
	 * Evaluation measures it around the warp plane normal in the root's space, which needs the pose's root bone that PostUpdate cannot see.
	 * Empty when the source does not predict or nothing gives the clip's own root motion.
	 */
	UE::UAF::LocomotionWarping::FPredictedRootMotion PredictedRootMotion;

	/** The weight PredictedRootMotion gave at the latest evaluation, 1 when it is empty. */
	float PredictedConsistencyWeight = 1.0f;

	/**
	 * Whether the last evaluation was skipped for LOD or the console variable.
	 * PostUpdate skips the Predicted measure while it is set, because nothing would read it.
	 */
	bool bWasSkippedLastEvaluation = false;

	// Consistency, carried between evaluations.

	/** Blended weight applied to the affected warps, and the weight it blends toward. */
	float ConsistencyWeight = 1.0f;
	float ConsistencyTargetWeight = 1.0f;

	/** The Last Frame and Predicted rates measured at the latest update, kept for tracing. */
	UE::UAF::LocomotionWarping::FRootMotionRates LastFrameRates;
	UE::UAF::LocomotionWarping::FRootMotionRates PredictedRates;

	/** The previous update's planar root velocity, in the root's space at the start of that update, for Last Frame. */
	FVector LastRootMotionVelocity = FVector::ZeroVector;
	bool bHasLastRootMotion = false;

	// Warp state, carried between evaluations.
	// A paused update (zero delta time) reuses it and warps the pose again.

	FInputClampState StrideScaleModifierState;
	float StrideScale = 1.0f;

	/** Component space direction the strides scale along, held while the root motion gives none. */
	FVector StrideDirection = FVector::ForwardVector;

	/** The strafe angles are kept unscaled by alpha, so a partial alpha does not compound into the interpolation. */
	float StrafeAngleRad = 0.0f;
	float StrafeTargetAngleRad = 0.0f;
	FVector StrafeRootMotionDirection = FVector::ZeroVector;

	/**
	 * Whether StrafeTargetAngleRad holds the previous update's target, so its change can be followed.
	 * Cleared while the node is not warping, so the first update back eases in instead of following a change across the gap.
	 */
	bool bHasStrafeTarget = false;

	/**
	 * Whether the previous target was measured from a travel direction, rather than relaxed to 0 under Min Speed.
	 * Only a target measured both updates has a turn of the character to follow.
	 */
	bool bWasStrafeTargetMeasured = false;

	/** World rotation of the root at the previous update, to measure how far the character turned since. */
	FQuat StrafePreviousRootRotation = FQuat::Identity;

	/**
	 * Arc state.
	 * The foot offset amount runs from -1 to 1, signed as the curvature, and is kept unscaled by alpha.
	 * The direction is in the root's space, as the root motion it follows is.
	 */
	float Curvature = 0.0f;
	float ArcOffsetAmount = 0.0f;
	FVector ArcDirection = FVector::ForwardVector;

	/**
	 * A copy per instance, because solving updates the spring it holds.
	 * The settings are taken from the desc before each solve, so edits apply live, and only the spring's motion carries over.
	 */
	FIKFootPelvisPullDownSolver PelvisIKFootSolver;

	/** The last knee bend direction found per leg, used while a leg is too straight to give one. */
	TArray<FVector, TInlineAllocator<2>> LastKneeDirections;

	/** Whether an evaluation has produced the warp state, so a paused update has something to reuse. */
	bool bHasWarpState = false;

	/** The warp plane normal in the root's space, which the root motion is in. Found from the pose's root bone each evaluation. */
	FVector RootMotionWarpPlaneNormal = FVector::UpVector;

	/** Bone indices and reference pose data, rebuilt when the bone set or the desc's bones change. */
	UE::UAF::LocomotionWarping::FBoneSetup BoneSetup;

private:
	/**
	 * Returns every piece of carried warp state to neutral, the consistency weight and the pelvis spring included.
	 * Called while the node is off, so the first update back eases in from the clip instead of resuming from before the gap.
	 */
	void ResetWarpState();

	/**
	 * Returns the stride, strafe and arc state to neutral, and keeps the consistency weight.
	 * Called while every warp weight is zero, so the warps ease in from the clip when the weight returns.
	 * The consistency weight is kept because it can be what holds the weights at zero, and it must blend back in from there.
	 */
	void ResetPoseWarpState();

	/**
	 * Blends ConsistencyWeight toward this update's target weight and returns it.
	 * The target is the Last Frame weight, the Predicted weight, or the lower of the two, as the source asks.
	 * RootMotionDelta is unset when the pose carries no root motion.
	 */
	float UpdateConsistencyWeight(const TOptional<FTransform>& RootMotionDelta);

	/** Forgets the previous update's root motion, so Last Frame does not compare across a gap in evaluation. */
	void ResetLastFrameConsistency();

	/**
	 * Rebuilds BoneSetup when the bone set, the reference pose or the desc's bone names changed.
	 * Returns whether the pelvis, the IK foot root and at least one leg are in the bone set.
	 */
	bool RefreshBoneSetup(const UE::UAF::FTypedSetSchema& BoneSet, const UE::UAF::TBoundValueMap<FBoneTransformAnimationAttribute>* ReferencePose);

	/**
	 * Advances the stride scale, strafe angle, curvature and arc foot offsets by one update.
	 * RootRotation is the root bone's component space rotation, which takes the root motion into component space.
	 * Returns the root motion speed.
	 */
	float UpdateWarpState(const FTransform& RootMotionDelta, const FQuat& RootRotation);

	/** Takes the pelvis solver's settings from the desc, keeping the spring's position and velocity. */
	void RefreshPelvisSolverSettings();
};
