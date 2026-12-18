// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/BitArray.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "UAF/AnimOpCore/UAFAnimOp.h"
#include "UAF/ValueRuntime/ValueSpace.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "UAFCrossInertialFilterAnimOp.generated.h"

#define UE_API UAFANIMNODE_API

class FArchive;
class UUAFAttributeSchema;

namespace UE::UAF
{
	class FTypedSetSchema;
}

/**
 * Swaps the high frequency motion of a source pose for that of a target pose.
 * The op keeps per-bone state between evaluations, so an instance belongs to one blend.
 * B is the input at the top of the stack (the target) and A is the input below it (the source).
 * The op pops both and pushes only the filtered source.
 * Each filtered source bone transform is B + LowPass(A - B), which equals LowPass(A) + HighPass(B).
 * Rotations take the difference as a rotation vector, and scales take it additively, so an overshooting spring can make a scale zero or negative.
 * LowPass is a SpringMath::CriticalSpringDamper per bone that tracks the difference between source and target.
 * The spring smoothing time sets the cut off.
 * At the first evaluation the springs hold the whole difference, so the filtered source equals the source.
 * A cross fade from the filtered source to the target is a cross inertial blend, so the caller keeps the target for the cross fade.
 * With a smoothing time of zero the cross inertial blend is a cross fade.
 * With long smoothing times it approaches cubic inertialization over the blend time.
 * Curves and other attributes of the source pass through unfiltered.
 * The op pushes the source unfiltered when either input has no bone transforms, the source is additive, the inputs differ in named set, value space or bone transform type, or the smoothing time is zero.
 * The spring state is not serialized, so a restored op restarts its springs from the current difference.
 */
USTRUCT()
struct FUAFCrossInertialFilterAnimOp : public UE::UAF::FUAFAnimOp
{
	GENERATED_BODY()
	UAF_DECLARE_ANIMOP(FUAFCrossInertialFilterAnimOp)

	UE_API FUAFCrossInertialFilterAnimOp();

	/**
	 * Sets the blend time in seconds.
	 * Extra damping scales the spring velocities by (BlendTime / (BlendTime + 2t))^2 at time t, so they fall to a ninth by the end of the blend.
	 * Blend times below UE_SMALL_NUMBER are clamped to UE_SMALL_NUMBER.
	 */
	UE_API void SetBlendTime(float InBlendTime);

	/**
	 * Sets the smoothing time of the springs in seconds.
	 * A negative smoothing time is clamped to zero.
	 */
	UE_API void SetSmoothingTime(float InSmoothingTime);

	/**
	 * Advances the blend by DeltaTime seconds.
	 * The time accumulates until the next evaluation, so updates without an evaluation are not lost.
	 * A negative DeltaTime is clamped to zero.
	 */
	UE_API void Advance(float DeltaTime);

	// FUAFAnimOp impl
	UE_API virtual void NetSerialize(FArchive& Ar) override;
	UE_API virtual void EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator) override;

protected:
	// Resizes the spring arrays to NumBones bones that have never been filtered.
	void ResetBoneSprings(int32 NumBones);

	UPROPERTY(VisibleAnywhere, Category = Properties)
	float BlendTime = UE_SMALL_NUMBER;

	UPROPERTY(VisibleAnywhere, Category = Properties)
	float SmoothingTime = 0.0f;

	// Time since the blend started.
	UPROPERTY(VisibleAnywhere, Category = Properties)
	float TimeElapsed = 0.0f;

	// Time advanced since the last evaluation.
	UPROPERTY(VisibleAnywhere, Category = Properties)
	float PendingDeltaTime = 0.0f;

	// Spring state with one entry per binding index of the LOD 0 bone set, so bones that stay in the LOD keep their state across LOD changes.
	TArray<FVector3f> TranslationOffsets;
	TArray<FVector3f> TranslationVelocities;
	TArray<FVector3f> RotationOffsets;
	TArray<FVector3f> RotationVelocities;

	// Unwrapped rotation difference of the previous evaluation, which picks the winding of the next difference.
	TArray<FVector3f> RotationDifferences;

	TArray<FVector3f> ScaleOffsets;
	TArray<FVector3f> ScaleVelocities;

	// Count of the last evaluation that filtered each bone.
	// A bone that missed the previous evaluation snaps its offsets to the current difference.
	TArray<uint32> LastEvaluations;

	// Whether the velocities of each bone hold the change in the difference over the first step.
	TBitArray<> VelocitiesInitialized;

	// LOD 0 bone set that the spring arrays were built for.
	// Another set means another skeleton, so the state resets.
	// The op only compares it and never dereferences it.
	const UE::UAF::FTypedSetSchema* StateBoneSet = nullptr;

	// Attribute schema that owns StateBoneSet.
	// A rebuilt schema can reuse the address of StateBoneSet, and the weak pointer catches that.
	TWeakObjectPtr<const UUAFAttributeSchema> StateAttributeSchema;

	// Value space of the offsets.
	// The offsets mean something else in another space, so the state resets.
	UE::UAF::FValueSpace StateValueSpace;

	// Count of evaluations, compared with LastEvaluations.
	// It is at least two during an evaluation, so a reset bone, whose count is zero, never looks like it took part in the previous evaluation.
	uint32 EvaluationCount = 1;
};

#undef UE_API
