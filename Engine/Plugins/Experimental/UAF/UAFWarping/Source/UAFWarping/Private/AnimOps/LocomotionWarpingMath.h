// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "UAF/Attributes/AttributeSetIndex.h"
#include "UAF/Attributes/EngineAttributes.h"
#include "UAF/Attributes/TypedSetSchema.h"
#include "UAF/ValueRuntime/BoundValueMap.h"
#include "UObject/NameTypes.h"

struct FIKFootPelvisPullDownSolver;
struct FTransformTrajectory;
struct FUAFLocomotionWarpingNodeDesc;

namespace UE::UAF
{
struct IUAFAnimNodeTimeline;
struct IUAFRootMotionProvider;
}

// The maths Locomotion Warping shares between its node and its AnimOp.
// Kept free of node and pose state so the tests can reach it.
namespace UE::UAF::LocomotionWarping
{
/**
 * Half width of the window a trajectory velocity is measured over.
 * Wide enough to span the gap between samples at a single time, narrow enough to stay local.
 */
inline constexpr float VelocityHalfWindowSeconds = 0.05f;

/** Most samples the Predicted consistency source takes, each one after the first costing a root motion extraction. */
inline constexpr int32 MaxConsistencySampleCount = 9;

/**
 * How fast a clip's root motion is changing, measured relative to the root.
 * Larger is less consistent.
 */
struct FRootMotionRates
{
	/**
	 * Change of the planar direction of travel.
	 * Zero unless both velocities compared are above Min Speed.
	 */
	float DirectionChangeDegreesPerSecond = 0.0f;

	/**
	 * Change of the planar speed, as a fraction of the faster speed compared.
	 * Zero unless that speed is above Min Speed.
	 */
	float SpeedChangeFractionPerSecond = 0.0f;

	/** Turn rate of the root's own rotation around the warp plane normal. */
	float RootYawDegreesPerSecond = 0.0f;

	void MaxWith(const FRootMotionRates& Other)
	{
		DirectionChangeDegreesPerSecond = FMath::Max(DirectionChangeDegreesPerSecond, Other.DirectionChangeDegreesPerSecond);
		SpeedChangeFractionPerSecond = FMath::Max(SpeedChangeFractionPerSecond, Other.SpeedChangeFractionPerSecond);
		RootYawDegreesPerSecond = FMath::Max(RootYawDegreesPerSecond, Other.RootYawDegreesPerSecond);
	}
};

/** The part of the clip the Predicted consistency source samples, in the clip's own time. */
struct FPredictionWindow
{
	float LookBehindTime = 0.1f;
	float LookAheadTime = 0.3f;
	int32 SampleCount = 5;
};

/**
 * A clip's root motion over its prediction window, as neighboring segments of equal length.
 * Each segment is in the root's space at the segment's start.
 */
struct FPredictedRootMotion
{
	TArray<FTransform, TFixedAllocator<MaxConsistencySampleCount - 1>> SegmentDeltas;
	float Interval = 0.0f;
};

/** A spine bone and its share of the turn back against the strafe angle. */
struct FSpineBone
{
	FAttributeSetIndex BoneIndex;
	float Weight = 0.0f;
};

/**
 * Returns the rates between two root velocities measured Interval seconds apart.
 * Each velocity is in the root's space at its own time, and only the part across Normal counts.
 * Normal is the warp plane normal in the root's space.
 * RootYawDeltaRad is how far the root turned around it over the interval.
 */
[[nodiscard]] FRootMotionRates MeasureRootMotionRates(const FVector& PreviousVelocity, const FVector& CurrentVelocity, float RootYawDeltaRad, float Interval, float MinSpeed, const FVector& Normal);

/**
 * Returns 1 below FullWeightRate and 0 at and above ZeroWeightRate, easing between.
 * A ZeroWeightRate of 0 or less ignores the measure and returns 1.
 */
[[nodiscard]] float GetRateWeight(float Rate, float FullWeightRate, float ZeroWeightRate);

/**
 * Returns the weight the desc's consistency thresholds give these rates, from 1 (consistent) to 0.
 * The lowest of the three measures wins.
 */
[[nodiscard]] float ComputeConsistencyWeight(const FUAFLocomotionWarpingNodeDesc& Desc, const FRootMotionRates& Rates);

/**
 * Samples the clip's root motion over the window around the clip's current time.
 * The provider and the timeline must belong to the same clip, so the window is in that clip's time.
 * Returns false, leaving OutRootMotion empty, when the clip or the window is too short to hold two segments.
 */
bool SamplePredictedRootMotion(const IUAFRootMotionProvider& RootMotionProvider, const IUAFAnimNodeTimeline& Timeline, const FPredictionWindow& Window,
	FPredictedRootMotion& OutRootMotion);

/**
 * Returns the largest rates between neighboring segments of the sampled root motion.
 * Normal is the warp plane normal in the root's space, as for MeasureRootMotionRates.
 */
[[nodiscard]] FRootMotionRates MeasurePredictedRootMotionRates(const FPredictedRootMotion& RootMotion, float MinSpeed, const FVector& Normal);

/**
 * Samples the clip's window and measures it, as SamplePredictedRootMotion and the overload above do.
 * Returns false when the clip or the window is too short to hold two segments.
 */
bool MeasurePredictedRootMotionRates(const IUAFRootMotionProvider& RootMotionProvider, const IUAFAnimNodeTimeline& Timeline, const FPredictionWindow& Window, float MinSpeed,
	const FVector& Normal, FRootMotionRates& OutRates);

/**
 * Returns the signed angle from From to To around Axis.
 * Both must be normalized.
 */
[[nodiscard]] float SignedAngleRadBetweenNormals(const FVector& From, const FVector& To, const FVector& Axis);

/**
 * Eases a requested hip-to-foot distance in toward MaxDistance instead of stopping it there.
 * The ease starts SoftDistance before MaxDistance, or at the animated length when that is longer, so the animated pose is never shortened.
 * The curve leaves the start with a slope of 1, so the knee keeps moving smoothly as the leg runs out of reach.
 */
[[nodiscard]] float SoftLimitReach(float Distance, float AnimatedLength, float MaxDistance, float SoftDistance);

/**
 * Returns where the pelvis moves to along Axis so each foot keeps its distance from it, as near as one axis allows.
 * This is the solver's own solve with every step kept on the axis, so it uses the solver's settings and advances its spring.
 * Moving only along the axis, the pelvis drops toward the feet without leaning toward them.
 * Axis must be normalized, and FootDistances and FootLocations must be the same length and not empty.
 */
[[nodiscard]] FVector SolvePelvisAlongAxis(FIKFootPelvisPullDownSolver& Solver, const FVector& PelvisLocation, const FVector& Axis, TConstArrayView<float> FootDistances,
	TConstArrayView<FVector> FootLocations, float DeltaTime);

/**
 * Returns the planar velocity around Time.
 * The window slides to stay inside the samples that exist, so a time without history, or past the last sample, still has a velocity.
 * Returns zero when the window has no width left.
 * The trajectory must hold at least one sample.
 */
[[nodiscard]] FVector GetPlanarVelocityAtTime(const FTransformTrajectory& Trajectory, float Time, const FVector& Up);

/**
 * Returns the signed curvature of the path through the samples at -HalfWindow, 0 and +HalfWindow.
 * This is the Menger curvature: twice the sine of the turn between the two chords, over the distance between the ends.
 * It is exact on a circle, and zero for a reversal, so a pivot gets no arc.
 * Without enough history the window moves to 0, +HalfWindow and +2 x HalfWindow.
 * The window then slides to stay inside the samples that exist, so a trajectory with history but no future measures the history.
 * Positive turns right around Up.
 * The trajectory must hold at least one sample.
 */
[[nodiscard]] float ComputeCurvature(const FTransformTrajectory& Trajectory, float HalfWindow, const FVector& Up, float MinSpeed);

/**
 * Clamps turns tighter than MinTurnRadius to it.
 * Returns 0 for a non-finite curvature.
 */
[[nodiscard]] float ApplyMinTurnRadius(float Curvature, float MinTurnRadius);

/** Returns the component space transform of a bone, walking the local pose so it includes any edit already written to an ancestor. */
[[nodiscard]] FTransform GetComponentTransform(const TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex);

/**
 * Returns the component space transform of a bone whose ancestor's component space transform is already known.
 * Walks only up to that ancestor, and falls back to the whole chain when it is not one.
 */
[[nodiscard]] FTransform GetComponentTransformBelow(const TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex,
	FAttributeSetIndex AncestorIndex, const FTransform& AncestorComponentTransform);

/**
 * Writes a component space transform as a local one, against the parent's current component transform.
 * Write parents before children, because a child written first would be taken against its parent's old transform.
 * A transform that comes out non-finite is not written.
 */
void SetComponentTransform(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex, const FTransform& ComponentTransform);

/**
 * SetComponentTransform for a bone whose parent's component space transform the caller already holds.
 * Uses KnownParentComponentTransform when KnownParentIndex is the bone's parent, and walks to the root otherwise.
 */
void SetComponentTransformUnder(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex,
	const FTransform& ComponentTransform, FAttributeSetIndex KnownParentIndex, const FTransform& KnownParentComponentTransform);

/**
 * Turns a bone's local rotation by AngleRad about a component space axis.
 * ComponentRotation is the bone's component space rotation, which gives the axis in the bone's space.
 */
void TurnLocalBoneAboutComponentAxis(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, FAttributeSetIndex BoneIndex, const FQuat& ComponentRotation, const FVector& Axis,
	float AngleRad);

[[nodiscard]] bool IsBoneChildOf(FAttributeSetIndex ChildIndex, FAttributeSetIndex ParentIndex, const FTypedSetSchema& BoneSet);

/**
 * Returns the ancestor of a bone, or the bone itself, whose parent is the root.
 * These are the bones the Strafe body turn rotates.
 */
[[nodiscard]] FAttributeSetIndex FindRootChildAncestor(FAttributeSetIndex BoneIndex, const FTypedSetSchema& BoneSet);

/**
 * Spreads a weight of 1 over each chain of spine bones, as the engine Strafe Warping node does.
 * Names not on the skeleton are skipped.
 * The result is sorted parent first.
 */
void InitializeSpineBones(TArray<FSpineBone, TInlineAllocator<16>>& OutSpineBones, TConstArrayView<FName> SpineBoneNames, const FTypedSetSchema& BoneSet);
}
