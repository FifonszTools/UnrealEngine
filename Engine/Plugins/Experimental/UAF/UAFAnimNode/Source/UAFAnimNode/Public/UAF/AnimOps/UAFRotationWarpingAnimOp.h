// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "UAF/AnimOpCore/UAFAnimOp.h"
#include "UObject/NameTypes.h"

#include "UAFRotationWarpingAnimOp.generated.h"

#define UE_API UAFANIMNODE_API

namespace UE::UAF
{
struct IUAFAnimNodeTimeline;
struct IUAFRootMotionProvider;
}

/**
 * Turns the root motion so the character reaches TargetOrientation.
 * It first scales the clip's own root motion turn, then a spring closes the error that is left.
 */
USTRUCT()
struct FUAFRotationWarpingAnimOp : public UE::UAF::FUAFAnimOp
{
	GENERATED_BODY()
	UAF_DECLARE_ANIMOP(FUAFRotationWarpingAnimOp)

	FUAFRotationWarpingAnimOp();

	// FUAFAnimOp impl
	UE_API virtual void EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator) override;

	/** Seconds since the last update. At 0 nothing steps, and the spring keeps its velocity. */
	float DeltaTime = 0.0f;

	/** Weight of the warp, from 0 to 1. Ignored when bUseAlphaAttribute is set. */
	float Alpha = 1.0f;

	/** Whether the alpha comes from AlphaAttributeName rather than from Alpha. */
	bool bUseAlphaAttribute = false;

	/**
	 * Float attribute that drives the alpha.
	 * Read only when bUseAlphaAttribute is set.
	 * An attribute this AnimOp cannot find gives zero weight.
	 */
	FName AlphaAttributeName;

	/**
	 * Spring state.
	 * Zeroed on any update where the spring does not run, so it never resumes with a stale velocity.
	 * A paused update keeps it.
	 */
	FVector AngularVelocity = FVector::ZeroVector;

	/** World space orientation the root turns toward. */
	FQuat TargetOrientation = FQuat::Identity;

	/** World space root transform. The error to the target is measured from its rotation. */
	FTransform RootBoneTransform = FTransform::Identity;

	// The settings below mean what they do on FUAFRotationWarpingNodeDesc.
	// The node clamps them, and the defaults match the desc.

	float TurnPredictionTime = 0.2f;
	float DisableScalingBelowSpeed = 1.0f;
	float DisableScalingBelowTurn = 1.0f;
	float MinScaleRatio = 0.5f;
	float MaxScaleRatio = 1.5f;
	float SpringSmoothingTime = 0.3f;
	float DisableSpringBelowSpeed = 1.0f;
	float DisableSpringBelowTurn = -1.0f;

	/**
	 * The clip's root motion and timeline, for the predicted turn.
	 * The node sets both from the same clip, or neither.
	 * With either null there is no prediction.
	 */
	const UE::UAF::IUAFRootMotionProvider* RootMotionProvider = nullptr;
	const UE::UAF::IUAFAnimNodeTimeline* Timeline = nullptr;
};

#undef UE_API
