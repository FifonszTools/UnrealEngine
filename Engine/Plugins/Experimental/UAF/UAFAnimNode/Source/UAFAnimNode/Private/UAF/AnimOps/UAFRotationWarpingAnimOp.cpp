// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UAF/AnimOps/UAFRotationWarpingAnimOp.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Math/SpringMath.h"
#include "Misc/ScopeExit.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"
#include "UAF/AnimOpCore/UAFAnimOpValueEvaluator.h"
#include "UAF/AnimOps/UAFWarpingAnimOpUtils.h"
#include "VisualLogger/VisualLogger.h"

namespace UE::UAF::RotationWarping::Private
{
static bool bEnabled = true;
static FAutoConsoleVariableRef CVarEnabled(
	TEXT("a.UAF.RotationWarping.Enabled"),
	bEnabled,
	TEXT("Enables Rotation Warping for UAF. False turns every Rotation Warping node off, as an alpha of 0 would.")
);

// Steering became Rotation Warping, and its switch went with it.
static FAutoConsoleVariableDeprecated CVarSteeringEnabled(
	TEXT("a.UAF.Steering.Enabled"),
	TEXT("a.UAF.RotationWarping.Enabled"),
	TEXT("6.0"),
	EShadowCVarBehavior::Warn
);
}

FUAFRotationWarpingAnimOp::FUAFRotationWarpingAnimOp()
	: FUAFAnimOp(1, 1)
{
	InitializeAs<FUAFRotationWarpingAnimOp>();
}

void FUAFRotationWarpingAnimOp::EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator)
{
	using namespace UE::UAF;

	SCOPED_NAMED_EVENT(AnimOp_RotationWarping, FColor::Blue);

	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DeltaTime", DeltaTime);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "Alpha", Alpha);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "TurnPredictionTime", TurnPredictionTime);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DisableScalingBelowSpeed", DisableScalingBelowSpeed);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DisableScalingBelowTurn", DisableScalingBelowTurn);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "MinScaleRatio", MinScaleRatio);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "MaxScaleRatio", MaxScaleRatio);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "SpringSmoothingTime", SpringSmoothingTime);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DisableSpringBelowSpeed", DisableSpringBelowSpeed);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "DisableSpringBelowTurn", DisableSpringBelowTurn);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "AngularVelocity", FStructView::Make(AngularVelocity));
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "TargetOrientation", FStructView::Make(TargetOrientation));
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "RootBoneTransform", FStructView::Make(RootBoneTransform));

	// No time has passed, so nothing steps.
	// The spring keeps its velocity across the pause.
	if (DeltaTime <= UE_SMALL_NUMBER)
	{
		return;
	}

	bool bScalingActive = false;
	bool bSpringActive = false;
	ON_SCOPE_EXIT
	{
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "bScalingActive", bScalingActive);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "bSpringActive", bSpringActive);

		if (!bSpringActive)
		{
			AngularVelocity = FVector::ZeroVector;
		}
	};

	if (!RotationWarping::Private::bEnabled)
	{
		return;
	}

	FPoseValueBundleCoWRef* ValueBundle = Evaluator.GetEvaluationStack().PeekMutable();
	check(ValueBundle != nullptr);

	// Read through the const pose, so updates where every gate is closed force no copy-on-write.
	const FPoseValueBundle& InputPose = ValueBundle->Get();
	if (InputPose.IsEmpty())
	{
		return;
	}

	const float EffectiveAlpha = bUseAlphaAttribute ? Warping::ReadAlphaAttribute(InputPose, AlphaAttributeName) : Alpha;
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "EffectiveAlpha", EffectiveAlpha);

	if (EffectiveAlpha <= UE_SMALL_NUMBER)
	{
		return;
	}

	const TOptional<FTransform> IncomingRootMotion = Warping::FindRootMotionDelta(InputPose);
	if (!IncomingRootMotion.IsSet())
	{
		return;
	}
	FTransform ThisFrameRootMotionTransform = IncomingRootMotion.GetValue();

	const float CurrentSpeed = ThisFrameRootMotionTransform.GetTranslation().Length() / DeltaTime;
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "CurrentSpeed", CurrentSpeed);

	const bool bScalingSpeedPassed = CurrentSpeed >= DisableScalingBelowSpeed;
	const bool bSpringSpeedPassed = CurrentSpeed >= DisableSpringBelowSpeed;
	if (!bScalingSpeedPassed && !bSpringSpeedPassed)
	{
		return;
	}

	// The spring needs the prediction as well as scaling, because it only closes the error the clip's own turn leaves.
	bool bHasPrediction = false;
	FRotator PredictedRootMotionRot = FRotator::ZeroRotator;
	if (Timeline != nullptr && RootMotionProvider != nullptr && TurnPredictionTime > 0.0f)
	{
		FUAFAnimNodeTimelineState TimelineState;
		Timeline->GetTimelineState(TimelineState);

		const FTransform PredictedRootMotionTransform = RootMotionProvider->ExtractRootMotion(TimelineState.CurrentTime, TurnPredictionTime, TimelineState.bIsLooping);
		PredictedRootMotionRot = FRotator(PredictedRootMotionTransform.GetRotation());
		bHasPrediction = true;

		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "PredictedYaw", PredictedRootMotionRot.Yaw);
	}

	const float PredictedYaw = PredictedRootMotionRot.Yaw;
	const float AbsPredictedYaw = FMath::Abs(PredictedYaw);

	// A predicted turn under Disable Scaling Below Turn counts as no turn at all.
	const bool bClipTurns = bHasPrediction && AbsPredictedYaw >= DisableScalingBelowTurn;

	// The epsilon test guards the ratio's division even when DisableScalingBelowTurn is zero or negative.
	bScalingActive = bScalingSpeedPassed && bClipTurns && AbsPredictedYaw > UE_KINDA_SMALL_NUMBER;

	// Without a prediction the animated angle is unknown.
	// The spring runs anyway, rather than leave the character unable to turn.
	bSpringActive = bSpringSpeedPassed && (!bHasPrediction || AbsPredictedYaw >= DisableSpringBelowTurn);

	if (!bScalingActive && !bSpringActive)
	{
		return;
	}

	const FQuat RootBoneRotation = RootBoneTransform.GetRotation();
#if ENABLE_ANIM_DEBUG
	UE_VLOG_ARROW(Evaluator.GetHostObject(), "RotationWarping", Display,
		RootBoneTransform.GetLocation(),
		RootBoneTransform.GetLocation() + RootBoneRotation.GetRightVector() * 90,
		FColor::Green, TEXT(""));

	UE_VLOG_ARROW(Evaluator.GetHostObject(), "RotationWarping", Display,
		RootBoneTransform.GetLocation(),
		RootBoneTransform.GetLocation() + TargetOrientation.GetRightVector() * 100,
		FColor::Blue, TEXT(""));
#endif // ENABLE_ANIM_DEBUG

	FQuat DeltaToTargetOrientation = RootBoneRotation.Inverse() * TargetOrientation;

	if (bScalingActive)
	{
#if ENABLE_ANIM_DEBUG
		UE_VLOG_ARROW(Evaluator.GetHostObject(), "RotationWarping", Display,
			RootBoneTransform.GetLocation(),
			RootBoneTransform.GetLocation() + (PredictedRootMotionRot.Quaternion() * RootBoneRotation).GetRightVector() * 100,
			FColor::Orange, TEXT(""));
#endif // ENABLE_ANIM_DEBUG

		// Measure the target from the end of the clip's own turn, the short way round.
		const float YawToTargetOrientation = PredictedYaw + FMath::FindDeltaAngleDegrees(PredictedYaw, FRotator(DeltaToTargetOrientation).Yaw);

		float Ratio = YawToTargetOrientation / PredictedYaw;
		Ratio = FMath::Clamp(Ratio, MinScaleRatio, MaxScaleRatio);
		Ratio = FMath::Lerp(1.0f, Ratio, EffectiveAlpha);
		UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "Ratio", Ratio);

		FRotator ThisFrameRootMotionRotator(ThisFrameRootMotionTransform.GetRotation());
		ThisFrameRootMotionRotator.Yaw *= Ratio;
		ThisFrameRootMotionTransform.SetRotation(FQuat(ThisFrameRootMotionRotator));

		PredictedRootMotionRot.Yaw *= Ratio;
	}

	// A clip that turns reaches the end of its predicted turn on its own, scaled or not.
	// The spring only closes the error left after that turn.
	if (bClipTurns)
	{
		DeltaToTargetOrientation = PredictedRootMotionRot.Quaternion().Inverse() * DeltaToTargetOrientation;
	}

	if (bSpringActive)
	{
		FQuat SpringCorrection = FQuat::Identity;
		SpringMath::CriticalSpringDamperQuat(SpringCorrection, AngularVelocity, DeltaToTargetOrientation, SpringSmoothingTime, DeltaTime);

#if ENABLE_ANIM_DEBUG
		UE_VLOG_ARROW(Evaluator.GetHostObject(), "RotationWarping", Display,
			RootBoneTransform.GetLocation(),
			RootBoneTransform.GetLocation() + (RootBoneTransform.GetRotation() * SpringCorrection).GetRightVector() * 120,
			FColor::Magenta, TEXT(""));
#endif // ENABLE_ANIM_DEBUG

		const FQuat ThisFrameRotation = ThisFrameRootMotionTransform.GetRotation() * SpringCorrection;

#if ENABLE_ANIM_DEBUG
		UE_VLOG_ARROW(Evaluator.GetHostObject(), "RotationWarping", Display,
			RootBoneTransform.GetLocation(),
			RootBoneTransform.GetLocation() + (RootBoneTransform.GetRotation() * ThisFrameRotation).GetRightVector() * 140,
			FColor::Red, TEXT(""));
#endif // ENABLE_ANIM_DEBUG

		ThisFrameRootMotionTransform.SetRotation(FQuat::Slerp(ThisFrameRootMotionTransform.GetRotation(), ThisFrameRotation, EffectiveAlpha));
	}

	Warping::SetRootMotionDelta(ValueBundle->GetMutable(), ThisFrameRootMotionTransform);
}
