// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/InputScaleBias.h"
#include "Animation/TrajectoryTypes.h"
#include "AnimOps/UAFLocomotionWarpingAnimOp.h"
#include "BindableValue/UAFBindableTypes.h"
#include "BoneControllers/BoneControllerSolvers.h"
#include "Containers/Array.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Module/UAFMeshTransformComponent.h"
#include "UAF/AnimNodeCore/IUAFNodeComponentCache.h"
#include "UAF/AnimNodeCore/UAFModifierAnimNode.h"
#include "UAF/AnimNodeCore/UAFOverlayModifierAnimNode.h"
#include "UObject/NameTypes.h"

#include "UAFLocomotionWarpingNode.generated.h"

/** Where the legs are solved after warping. */
UENUM()
enum class EUAFLocomotionWarpingIKMode : uint8
{
	/** Solve a two-bone IK on each leg in this node, and write the IK foot bones to match. */
	Internal,

	/** Write only the pelvis, the thighs and the IK foot bones, and leave the legs to a later IK node. */
	External,
};

/** Which root motion the consistency weight is measured from. */
UENUM()
enum class EUAFLocomotionWarpingConsistencySource : uint8
{
	/**
	 * No consistency weight.
	 * The warps keep full weight.
	 */
	Disabled,

	/**
	 * This update's root motion against the previous update's, as blended into the pose.
	 * Costs almost nothing, but reacts one update late, so the warps start fading once the change has begun.
	 */
	LastFrame,

	/**
	 * The newest playing clip's own root motion.
	 * It is sampled around the clip's current time, so the warps fade before a change reaches the pose.
	 * Costs one root motion extraction per sample after the first.
	 * Clips that give no root motion of their own, such as blend spaces, keep full weight.
	 */
	Predicted,

	/**
	 * The lower of the Last Frame and Predicted weights.
	 * Predicted sees changes coming, and Last Frame sees what the blend makes of them.
	 */
	Both,
};

/**
 * The bones of one leg.
 * All four are required.
 */
USTRUCT()
struct FUAFLocomotionWarpingLeg
{
	GENERATED_BODY()

	/** Top of the leg chain, below the pelvis. */
	UPROPERTY(EditAnywhere, Category = Settings)
	FName ThighBone;

	/** Knee of the leg chain. */
	UPROPERTY(EditAnywhere, Category = Settings)
	FName CalfBone;

	/**
	 * FK driven foot bone, the end of the leg chain.
	 * Gives the animated leg length.
	 */
	UPROPERTY(EditAnywhere, Category = Settings, meta = (DisplayName = "FK Foot Bone"))
	FName FKFootBone;

	/**
	 * IK driven foot bone.
	 * The warps move this bone.
	 */
	UPROPERTY(EditAnywhere, Category = Settings, meta = (DisplayName = "IK Foot Bone"))
	FName IKFootBone;
};

namespace UE::UAF::LocomotionWarping
{
/** Clamps the stride scale by default, so a clip moving while the character stands still cannot shrink the stride to nothing. */
[[nodiscard]] inline FInputClampConstants MakeDefaultStrideScaleModifier()
{
	FInputClampConstants Modifier;
	Modifier.bClampResult = true;
	Modifier.ClampMin = 0.5f;
	Modifier.ClampMax = 2.0f;
	return Modifier;
}
}

/**
 * Stride, Strafe and Arc warping in one node, driven by one trajectory.
 * The warps run in that order on one component space pose.
 * Then one leg reach pass keeps the legs from over extending, and the legs are solved here or left to a later node.
 * Each warp's alpha scales the warp itself: the stride scale toward 1, and the strafe angle and arc curvature toward 0.
 * The root motion gets the same warp, so a zero alpha is a pass-through.
 * Place it after Rotation Warping and before Offset Root Bone.
 */
USTRUCT(DisplayName = "Locomotion Warping")
struct FUAFLocomotionWarpingNodeDesc : public UE::UAF::FUAFOverlayModifierWeightDesc
{
	GENERATED_BODY()

	// The Properties category holds the settings every warp shares.
	// Each warp then has its own category, in the order the warps run.
	// The node is edited as an instanced struct, whose rows only group by category with EnableCategories, and which has no advanced section.
	// So rarely tuned settings go in an Advanced subcategory instead of using AdvancedDisplay.
	// The global alpha properties inherited from FUAFOverlayModifierWeightDesc have no EnableCategories, so they stay ungrouped.

	/**
	 * World space trajectory of the character.
	 * History samples come before time 0, the current sample at 0, and predicted samples after.
	 * Gives the speed Stride matches, the direction Strafe turns toward, and the curvature Arc bends along.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (EnableCategories, ShowOnNode, DisplayPriority = 1, BindableStructType = "/Script/Engine.TransformTrajectory"))
	FBindableStruct Trajectory = FBindableStruct(FTransformTrajectory());

	/**
	 * Speed below which the warps relax.
	 * Below this root motion speed, the stride scale eases to 1, and the strafe angle and curvature ease to 0, so starts, stops and idles are not warped.
	 * Below this trajectory speed, Strafe holds its last travel direction and Arc straightens.
	 * Stride keeps matching the trajectory speed, so a stop shortens the stride as the character slows.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (EnableCategories, DisplayPriority = 2, ClampMin = "0.0", ForceUnits = "CentimetersPerSecond"))
	FBindableFloat MinSpeed = 10.0f;

	/**
	 * Component space normal of the plane every warp works in.
	 * Strafe and Arc turn about it, Stride scales within its plane, and speeds and directions are measured across it.
	 * Zero falls back to component Z.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (EnableCategories, DisplayPriority = 3))
	FBindableVector WarpPlaneNormal = FVector::UpVector;

	/**
	 * The node is enabled when the current LOD is less than or equal to this threshold.
	 * -1 means it is always enabled.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (EnableCategories, DisplayName = "LOD Threshold", DisplayPriority = 4, ClampMin = "-1"))
	FBindableInt32 LODThreshold = INDEX_NONE;

	/** Moved along the Warp Plane Normal to keep the warped feet reachable. */
	UPROPERTY(EditAnywhere, Category = "Properties|Bones", meta = (EnableCategories))
	FName PelvisBone;

	/**
	 * Parent of the IK foot bones.
	 * Arc centers the turn on it, so it should sit under the character's root.
	 */
	UPROPERTY(EditAnywhere, Category = "Properties|Bones", meta = (EnableCategories, DisplayName = "IK Foot Root Bone"))
	FName IKFootRootBone;

	/** One entry per leg. */
	UPROPERTY(EditAnywhere, Category = "Properties|Bones", meta = (EnableCategories, TitleProperty = "ThighBone"))
	TArray<FUAFLocomotionWarpingLeg> Legs;

	/**
	 * Internal solves the legs here.
	 * External leaves them to a later IK node.
	 */
	UPROPERTY(EditAnywhere, Category = "Properties|Leg Reach", meta = (EnableCategories, DisplayName = "IK Mode"))
	EUAFLocomotionWarpingIKMode IKMode = EUAFLocomotionWarpingIKMode::Internal;

	/** Longest a leg may reach, as a fraction of its chain length (thigh to calf plus calf to foot). */
	UPROPERTY(EditAnywhere, Category = "Properties|Leg Reach", meta = (EnableCategories, ClampMin = "0.5", ClampMax = "1.0", ForceUnits = "Multiplier"))
	float MaxLegExtension = 0.99f;

	/**
	 * Distance before Max Leg Extension over which a leg's reach eases in, so the knee never locks straight or snaps.
	 * The animated leg length is never shortened, so an unwarped pose passes through.
	 * 0 is a hard limit.
	 */
	UPROPERTY(EditAnywhere, Category = "Properties|Leg Reach", meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "Centimeters"))
	float SoftLimitDistance = 5.0f;

	/**
	 * Moves the pelvis along the Warp Plane Normal to keep the warped feet in reach.
	 * Each warped foot keeps its animated distance from its hip, as near as one axis allows.
	 * Pelvis Adjustment Max Distance limits the move along that axis.
	 */
	UPROPERTY(EditAnywhere, Category = "Properties|Leg Reach|Advanced", meta = (EnableCategories, DisplayName = "Pelvis IK Foot Solver"))
	FIKFootPelvisPullDownSolver PelvisIKFootSolver;

	/**
	 * Fades the warps out while the clip's root motion changes direction or speed quickly, as in a pivot, and back in once it steadies.
	 * The weight scales each affected warp's alpha, so clips need no curve to turn warping off.
	 * Changes are measured relative to the root, so the character turning, by Rotation Warping or a spin, does not count.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories))
	EUAFLocomotionWarpingConsistencySource ConsistencySource = EUAFLocomotionWarpingConsistencySource::Disabled;

	/**
	 * Change of the root motion's direction below which the warps keep full weight.
	 * A steady turning clip changes by its turn rate.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "DegreesPerSecond",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float DirectionChangeRateFullWeight = 180.0f;

	/**
	 * Change of the root motion's direction at and above which the warps have no weight.
	 * 0 ignores direction changes.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "DegreesPerSecond",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float DirectionChangeRateZeroWeight = 540.0f;

	/**
	 * Change of the root motion's speed below which the warps keep full weight, as a fraction of the faster speed per second.
	 * 0.5 is the speed halving or doubling over one second.
	 * Walk and run cycles change speed with each step, so keep this above what a steady cycle reaches.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float SpeedChangeRateFullWeight = 2.0f;

	/**
	 * Change of the root motion's speed, as for Speed Change Rate Full Weight, at and above which the warps have no weight.
	 * Starts and stops count too.
	 * 0 ignores speed changes.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float SpeedChangeRateZeroWeight = 5.0f;

	/**
	 * Turn rate of the root motion's own rotation below which the warps keep full weight.
	 * In Last Frame, this includes any rotation a node before this one adds to the root motion, such as Rotation Warping.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "DegreesPerSecond",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float RootYawRateFullWeight = 180.0f;

	/**
	 * Turn rate of the root motion's own rotation at and above which the warps have no weight.
	 * 0 ignores the root's rotation.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "DegreesPerSecond",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float RootYawRateZeroWeight = 0.0f;

	/**
	 * Time the weight takes to fall from 1 to 0.
	 * Keep it short in Last Frame, which already reacts one update late.
	 * In Predicted, keep it no longer than Consistency Look Ahead Time, so the warps are gone before the change arrives.
	 * 0 is instant.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "s",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float ConsistencyBlendOutTime = 0.05f;

	/**
	 * Time the weight takes to rise from 0 to 1.
	 * Keep it longer than the blend out, so the warps return only once the change has settled.
	 * 0 is instant.
	 */
	UPROPERTY(EditAnywhere, Category = Consistency, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "s",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	float ConsistencyBlendInTime = 0.25f;

	/** Time ahead of the clip's current time that Predicted samples. */
	UPROPERTY(EditAnywhere, Category = "Consistency|Predicted", meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "s",
		EditCondition = "ConsistencySource == EUAFLocomotionWarpingConsistencySource::Predicted || ConsistencySource == EUAFLocomotionWarpingConsistencySource::Both"))
	float ConsistencyLookAheadTime = 0.3f;

	/** Time behind the clip's current time that Predicted samples, so the warps stay faded just after a change. */
	UPROPERTY(EditAnywhere, Category = "Consistency|Predicted", meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "s",
		EditCondition = "ConsistencySource == EUAFLocomotionWarpingConsistencySource::Predicted || ConsistencySource == EUAFLocomotionWarpingConsistencySource::Both"))
	float ConsistencyLookBehindTime = 0.1f;

	/**
	 * Samples spread evenly across the window, from 3 to 9.
	 * Each one after the first costs a root motion extraction.
	 * Fewer samples space them further apart, which smooths over short changes and can miss a quick one.
	 */
	UPROPERTY(EditAnywhere, Category = "Consistency|Predicted", meta = (EnableCategories, ClampMin = "3", ClampMax = "9",
		EditCondition = "ConsistencySource == EUAFLocomotionWarpingConsistencySource::Predicted || ConsistencySource == EUAFLocomotionWarpingConsistencySource::Both"))
	int32 ConsistencySampleCount = 5;

	/** Whether the consistency weight scales Stride Warping. */
	UPROPERTY(EditAnywhere, Category = "Consistency|Warps", meta = (EnableCategories, DisplayName = "Affect Stride",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	bool bConsistencyAffectsStride = true;

	/** Whether the consistency weight scales Strafe Warping. */
	UPROPERTY(EditAnywhere, Category = "Consistency|Warps", meta = (EnableCategories, DisplayName = "Affect Strafe",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	bool bConsistencyAffectsStrafe = true;

	/** Whether the consistency weight scales Arc Warping. */
	UPROPERTY(EditAnywhere, Category = "Consistency|Warps", meta = (EnableCategories, DisplayName = "Affect Arc",
		EditCondition = "ConsistencySource != EUAFLocomotionWarpingConsistencySource::Disabled"))
	bool bConsistencyAffectsArc = true;

	/** Strength of Stride Warping, multiplied by the global alpha. */
	UPROPERTY(EditAnywhere, Category = Stride, meta = (EnableCategories, ShowOnNode, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat StrideAlpha = 1.0f;

	/**
	 * Clamping and interpolation applied to the stride scale.
	 * Clamped to 0.5 to 2 by default.
	 */
	UPROPERTY(EditAnywhere, Category = Stride, meta = (EnableCategories, BindableStructType = "/Script/Engine.InputClampConstants"))
	FBindableStruct StrideScaleModifier = FBindableStruct(UE::UAF::LocomotionWarping::MakeDefaultStrideScaleModifier());

	/** Strength of Strafe Warping, multiplied by the global alpha. */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ShowOnNode, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat StrafeAlpha = 1.0f;

	/**
	 * Trajectory time at which Strafe reads the direction of travel.
	 * 0 strafes toward the current velocity.
	 * A small lead, such as 0.1 to 0.2, leans toward the near-future velocity, which helps in turns.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ShowOnNode, ForceUnits = "s"))
	FBindableFloat StrafeSampleTime = 0.0f;

	/**
	 * Turned back against the strafe angle so the upper body keeps facing forward.
	 * Listed in any order.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories))
	TArray<FName> SpineBones;

	/**
	 * Fraction of the strafe angle the lower body takes, from 0 to 1.
	 * The strides always take the full angle, and the spine turns the body's share back.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat PelvisRotationAlpha = 0.5f;

	/**
	 * How far the pelvis's position turns around the root with the strides, from 0 to 1.
	 * At 1 the clip's sway, bob and lean follow the travel direction instead of the clip's direction.
	 * 0 leaves the position as animated, as the engine Strafe Warping node does.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat PelvisSwayCorrectionAlpha = 1.0f;

	/**
	 * How far each stride shifts along the travel direction to stay centered on its hip, from 0 to 1.
	 * The strides turn more than the hips, so without it one foot lands ahead of its hip and the other behind.
	 * 0 turns the strides about the root, as the engine Strafe Warping node does.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat StrideShiftAlpha = 1.0f;

	/**
	 * Interpolation speed of the strafe angle toward its target, for direction changes faster than Max Direction Follow Rate.
	 * Higher is faster: about 63% of a change closes in 1 / speed seconds.
	 * 0 turns instantly.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ClampMin = "0.0"))
	FBindableFloat StrafeInterpSpeed = 10.0f;

	/**
	 * Fastest change of the travel or clip direction that the strafe angle follows directly, so gradual turns and arcs do not lag.
	 * Faster changes, such as a wall hit or a clip switch, ease in at Strafe Interp Speed.
	 * The character's own turn is always followed, and 0 eases every other change.
	 */
	UPROPERTY(EditAnywhere, Category = Strafe, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "DegreesPerSecond"))
	FBindableFloat MaxDirectionFollowRate = 720.0f;

	/** Largest angle Strafe turns the strides and the lower body by. */
	UPROPERTY(EditAnywhere, Category = "Strafe|Advanced", meta = (EnableCategories, ClampMin = "0.0", ClampMax = "180.0", ForceUnits = "Degrees"))
	float MaxStrafeAngle = 180.0f;

	/**
	 * When the angle between the clip's direction and the travel direction is above this, the clip's direction is reversed first.
	 * A forward clip moving backward is then warped by 0 degrees instead of 180.
	 * 0 disables this.
	 */
	UPROPERTY(EditAnywhere, Category = "Strafe|Advanced", meta = (EnableCategories, ClampMin = "0.0", ClampMax = "180.0", ForceUnits = "Degrees"))
	float ReverseClipAboveAngle = 90.0f;

	/** Strength of Arc Warping, multiplied by the global alpha. */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories, ShowOnNode, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat ArcAlpha = 1.0f;

	/**
	 * Half the trajectory window that the curvature is measured over: the samples at -time, 0 and +time.
	 * Without history the window moves to 0, +time and +2 x time.
	 */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories, ClampMin = "0.01", ForceUnits = "s"))
	FBindableFloat ArcSampleTime = 0.2f;

	/**
	 * Radius of the tightest turn the feet are bent for.
	 * Tighter turns bend as this one does.
	 * Keep it well above the distance between the feet.
	 * Turns wider than about 100 m are treated as straight.
	 */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories, ClampMin = "10.0", ForceUnits = "Centimeters"))
	FBindableFloat MinTurnRadius = 100.0f;

	/**
	 * Interpolation speed of the curvature toward its target.
	 * Higher is faster: about 63% of a change closes in 1 / speed seconds.
	 * 0 follows instantly.
	 */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories, ClampMin = "0.0"))
	FBindableFloat ArcInterpSpeed = 10.0f;

	/**
	 * How much each IK foot turns to follow the arc, as well as moving onto its circle.
	 * 0 keeps its animated rotation, and 1 turns it fully.
	 */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories, ClampMin = "0.0", ClampMax = "1.0"))
	FBindableFloat ArcFootRotationAlpha = 1.0f;

	/**
	 * Bend the root motion onto the arc as well, which turns the root by the arc's angle each update.
	 * Leave it off when Rotation Warping already owns the root's rotation.
	 */
	UPROPERTY(EditAnywhere, Category = Arc, meta = (EnableCategories))
	bool bWarpArcRootMotion = false;

	/**
	 * Offset in cm of the inside leg's stride, in full at Min Turn Radius and at or above Arc Foot Offset Max Speed.
	 * X is along the travel direction, positive forward, and Y is across it, positive away from the turn center.
	 * It scales down with wider turns and lower speeds, and a leg is inside or outside by its hip.
	 */
	UPROPERTY(EditAnywhere, Category = "Arc|Foot Offsets", meta = (EnableCategories, BindableStructType = "/Script/CoreUObject.Vector2D"))
	FBindableStruct ArcInsideFootOffset = FBindableStruct(FVector2D::ZeroVector);

	/**
	 * Offset in cm of the stride of the leg on the outside of the turn, as for Arc Inside Foot Offset.
	 */
	UPROPERTY(EditAnywhere, Category = "Arc|Foot Offsets", meta = (EnableCategories, BindableStructType = "/Script/CoreUObject.Vector2D"))
	FBindableStruct ArcOutsideFootOffset = FBindableStruct(FVector2D::ZeroVector);

	/** Trajectory speed at which the arc foot offsets start to apply. */
	UPROPERTY(EditAnywhere, Category = "Arc|Foot Offsets", meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "CentimetersPerSecond"))
	FBindableFloat ArcFootOffsetMinSpeed = 0.0f;

	/**
	 * Trajectory speed at which the arc foot offsets apply in full.
	 * When this is at or below Arc Foot Offset Min Speed, the offsets apply in full above the min speed.
	 */
	UPROPERTY(EditAnywhere, Category = "Arc|Foot Offsets", meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "CentimetersPerSecond"))
	FBindableFloat ArcFootOffsetMaxSpeed = 500.0f;

	/**
	 * Interpolation speed of the arc foot offsets.
	 * It is separate from Arc Interp Speed, so the feet can settle into and out of a turn more slowly than the bend.
	 * Higher is faster: about 63% of a change closes in 1 / speed seconds.
	 * 0 follows instantly.
	 */
	UPROPERTY(EditAnywhere, Category = "Arc|Foot Offsets", meta = (EnableCategories, ClampMin = "0.0"))
	FBindableFloat ArcFootOffsetInterpSpeed = 4.0f;

	/**
	 * Draw the warps in the viewport and to the Visual Logger.
	 * This shows the scale origins, the turn center, the strafe and arc directions, and the pelvis and the feet before and after warping.
	 * It also shows the reference pose hips after the strafe turn, with each foot's offset from its hip.
	 */
	UPROPERTY(EditAnywhere, Category = Debug, meta = (EnableCategories))
	bool bEnableDebugDraw = false;

	/** Scale of all debug drawing. */
	UPROPERTY(EditAnywhere, Category = Debug, meta = (EnableCategories, ClampMin = "0.0", ForceUnits = "Multiplier"))
	float DebugDrawScale = 1.0f;

	// FUAFAnimNodeDesc impl
	virtual UE::UAF::FUAFAnimNodePtr CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context) const override;
};

namespace UE::UAF
{
class FLocomotionWarpingNode : public FUAFModifierAnimNode, public IUAFNodeComponentCaches<FUAFMeshTransformComponent>
{
public:
	FLocomotionWarpingNode(FUAFAnimGraphUpdateContext& Context, const FUAFLocomotionWarpingNodeDesc& InData, const FUAFAnimNodePtr& Child = nullptr);

	virtual void PreUpdate(FUAFAnimGraphUpdateContext& Context) override;

	// Measures the Predicted consistency weight.
	// Runs after the child updates, so the clip's time is this update's.
	virtual void PostUpdate(FUAFAnimGraphUpdateContext& Context) override;

#if UAF_TRACE_ENABLED
	virtual FString GetDebugName() const override;
	virtual UStruct* GetDebugStruct() const override;
#endif

protected:
	// Whether the AnimOp can warp at all this update, judged from the last evaluation and this update's alphas.
	[[nodiscard]] bool IsAnyWarpWeighted() const;

	// Whether anything this update reads the Predicted consistency weight.
	[[nodiscard]] bool IsPredictedConsistencyUsed() const;

	const FUAFLocomotionWarpingNodeDesc& Data;

	FUAFLocomotionWarpingAnimOp WarpingAnimOp;

	FUAFOverlayModifierWeight OverlayWeight;

	// Kept between updates so binding the trajectory reuses its sample array.
	FTransformTrajectory Trajectory;
};
}
