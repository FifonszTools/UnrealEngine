// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimOps/LocomotionWarpingMath.h"

#include "AnimNode/UAFLocomotionWarpingNode.h"
#include "Animation/TrajectoryTypes.h"
#include "BoneControllers/BoneControllerSolvers.h"
#include "HAL/PlatformMisc.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"

namespace UE::UAF::LocomotionWarping
{
FRootMotionRates MeasureRootMotionRates(const FVector& PreviousVelocity, const FVector& CurrentVelocity, float RootYawDeltaRad, float Interval, float MinSpeed, const FVector& Normal)
{
	FRootMotionRates Rates;
	if (Interval <= UE_KINDA_SMALL_NUMBER)
	{
		return Rates;
	}

	const FVector PreviousPlanarVelocity = FVector::VectorPlaneProject(PreviousVelocity, Normal);
	const FVector CurrentPlanarVelocity = FVector::VectorPlaneProject(CurrentVelocity, Normal);
	const float PreviousSpeed = PreviousPlanarVelocity.Size();
	const float CurrentSpeed = CurrentPlanarVelocity.Size();
	const float SpeedThreshold = FMath::Max(MinSpeed, UE_KINDA_SMALL_NUMBER);

	// Relative to the faster speed, so the rate means the same at any gait.
	// Both under Min Speed is an idle, which Min Speed relaxes already.
	const float FasterSpeed = FMath::Max(PreviousSpeed, CurrentSpeed);
	if (FasterSpeed > SpeedThreshold)
	{
		Rates.SpeedChangeFractionPerSecond = FMath::Abs(CurrentSpeed - PreviousSpeed) / FasterSpeed / Interval;
	}

	// A velocity under Min Speed has no reliable direction.
	// The speed rate covers passing through it.
	if (PreviousSpeed > SpeedThreshold && CurrentSpeed > SpeedThreshold)
	{
		const float CosAngle = FMath::Clamp((PreviousPlanarVelocity / PreviousSpeed) | (CurrentPlanarVelocity / CurrentSpeed), -1.0f, 1.0f);
		Rates.DirectionChangeDegreesPerSecond = FMath::RadiansToDegrees(FMath::Acos(CosAngle)) / Interval;
	}

	Rates.RootYawDegreesPerSecond = FMath::Abs(FMath::RadiansToDegrees(FMath::UnwindRadians(RootYawDeltaRad))) / Interval;
	return Rates;
}

float GetRateWeight(float Rate, float FullWeightRate, float ZeroWeightRate)
{
	if (ZeroWeightRate <= 0.0f)
	{
		return 1.0f;
	}
	const float ClampedFullWeightRate = FMath::Min(FullWeightRate, ZeroWeightRate);
	if (ZeroWeightRate - ClampedFullWeightRate <= UE_KINDA_SMALL_NUMBER)
	{
		return Rate < ZeroWeightRate ? 1.0f : 0.0f;
	}
	return 1.0f - FMath::SmoothStep(ClampedFullWeightRate, ZeroWeightRate, Rate);
}

float ComputeConsistencyWeight(const FUAFLocomotionWarpingNodeDesc& Desc, const FRootMotionRates& Rates)
{
	const float DirectionWeight = GetRateWeight(Rates.DirectionChangeDegreesPerSecond, Desc.DirectionChangeRateFullWeight, Desc.DirectionChangeRateZeroWeight);
	const float SpeedWeight = GetRateWeight(Rates.SpeedChangeFractionPerSecond, Desc.SpeedChangeRateFullWeight, Desc.SpeedChangeRateZeroWeight);
	const float RootYawWeight = GetRateWeight(Rates.RootYawDegreesPerSecond, Desc.RootYawRateFullWeight, Desc.RootYawRateZeroWeight);
	return FMath::Min3(DirectionWeight, SpeedWeight, RootYawWeight);
}

bool SamplePredictedRootMotion(const IUAFRootMotionProvider& RootMotionProvider, const IUAFAnimNodeTimeline& Timeline, const FPredictionWindow& Window,
	FPredictedRootMotion& OutRootMotion)
{
	SCOPED_NAMED_EVENT(LocomotionWarping_SamplePredictedRootMotion, FColor::Orange);

	OutRootMotion.SegmentDeltas.Reset();
	OutRootMotion.Interval = 0.0f;

	FUAFAnimNodeTimelineState TimelineState;
	Timeline.GetTimelineState(TimelineState);
	const float Duration = TimelineState.Duration;
	if (Duration <= UE_KINDA_SMALL_NUMBER)
	{
		return false;
	}

	const float LookBehindTime = FMath::Max(Window.LookBehindTime, 0.0f);
	const float LookAheadTime = FMath::Max(Window.LookAheadTime, 0.0f);
	const float WindowLength = FMath::Min(LookBehindTime + LookAheadTime, Duration);
	const bool bIsLooping = TimelineState.bIsLooping;

	// The provider clamps its start time to the clip, so a looping window wraps its own start.
	// A non-looping window slides to stay inside the clip, so it keeps its length at either end.
	float WindowStartTime = 0.0f;
	if (bIsLooping)
	{
		WindowStartTime = FMath::Fmod(TimelineState.CurrentTime - LookBehindTime, Duration);
		if (WindowStartTime < 0.0f)
		{
			WindowStartTime += Duration;
		}
	}
	else
	{
		WindowStartTime = FMath::Clamp(TimelineState.CurrentTime - LookBehindTime, 0.0f, Duration - WindowLength);
	}

	const int32 SampleCount = FMath::Clamp(Window.SampleCount, 3, MaxConsistencySampleCount);
	const float Interval = WindowLength / static_cast<float>(SampleCount - 1);
	if (Interval <= UE_KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// Each segment comes back in the root's space at the segment's start, which is what Last Frame compares too.
	for (int32 SegmentIndex = 0; SegmentIndex < SampleCount - 1; ++SegmentIndex)
	{
		float SegmentStartTime = WindowStartTime + Interval * static_cast<float>(SegmentIndex);
		if (bIsLooping && SegmentStartTime >= Duration)
		{
			SegmentStartTime -= Duration;
		}

		OutRootMotion.SegmentDeltas.Add(RootMotionProvider.ExtractRootMotion(SegmentStartTime, Interval, bIsLooping));
	}
	OutRootMotion.Interval = Interval;
	return true;
}

FRootMotionRates MeasurePredictedRootMotionRates(const FPredictedRootMotion& RootMotion, float MinSpeed, const FVector& Normal)
{
	// The first segment has no predecessor, so it is compared with itself, which counts only its turn.
	FRootMotionRates Rates;
	if (RootMotion.Interval <= UE_KINDA_SMALL_NUMBER)
	{
		return Rates;
	}

	FVector PreviousVelocity = FVector::ZeroVector;
	for (int32 SegmentIndex = 0; SegmentIndex < RootMotion.SegmentDeltas.Num(); ++SegmentIndex)
	{
		const FTransform& SegmentDelta = RootMotion.SegmentDeltas[SegmentIndex];
		const FVector Velocity = SegmentDelta.GetTranslation() / RootMotion.Interval;
		const float RootYawDeltaRad = SegmentDelta.GetRotation().GetTwistAngle(Normal);
		Rates.MaxWith(MeasureRootMotionRates(SegmentIndex > 0 ? PreviousVelocity : Velocity, Velocity, RootYawDeltaRad, RootMotion.Interval, MinSpeed, Normal));
		PreviousVelocity = Velocity;
	}
	return Rates;
}

bool MeasurePredictedRootMotionRates(const IUAFRootMotionProvider& RootMotionProvider, const IUAFAnimNodeTimeline& Timeline, const FPredictionWindow& Window, float MinSpeed,
	const FVector& Normal, FRootMotionRates& OutRates)
{
	FPredictedRootMotion RootMotion;
	if (!SamplePredictedRootMotion(RootMotionProvider, Timeline, Window, RootMotion))
	{
		return false;
	}
	OutRates = MeasurePredictedRootMotionRates(RootMotion, MinSpeed, Normal);
	return true;
}

float SignedAngleRadBetweenNormals(const FVector& From, const FVector& To, const FVector& Axis)
{
	const float Angle = FMath::Acos(FMath::Clamp(From | To, -1.0f, 1.0f));
	return ((From ^ To) | Axis) >= 0.0f ? Angle : -Angle;
}

float SoftLimitReach(float Distance, float AnimatedLength, float MaxDistance, float SoftDistance)
{
	const float SoftStart = FMath::Max(MaxDistance - SoftDistance, AnimatedLength);
	if (Distance <= SoftStart)
	{
		return Distance;
	}
	const float Room = MaxDistance - SoftStart;
	if (Room <= UE_KINDA_SMALL_NUMBER)
	{
		return SoftStart;
	}
	return SoftStart + Room * (1.0f - FMath::Exp(-(Distance - SoftStart) / Room));
}

FVector SolvePelvisAlongAxis(FIKFootPelvisPullDownSolver& Solver, const FVector& PelvisLocation, const FVector& Axis, TConstArrayView<float> FootDistances,
	TConstArrayView<FVector> FootLocations, float DeltaTime)
{
	check(!FootLocations.IsEmpty() && FootLocations.Num() == FootDistances.Num());

	// Each step moves the pelvis to the average of where each foot alone would put it, then keeps only the part along the axis.
	const double PerFootWeight = 1.0 / static_cast<double>(FootLocations.Num());
	double Adjustment = 0.0;
	for (int32 Iteration = 0; Iteration < Solver.PelvisAdjustmentMaxIter; ++Iteration)
	{
		const FVector AdjustedLocation = PelvisLocation + Axis * Adjustment;
		FVector IdealLocation = FVector::ZeroVector;
		for (int32 FootIndex = 0; FootIndex < FootLocations.Num(); ++FootIndex)
		{
			const FVector& FootLocation = FootLocations[FootIndex];
			IdealLocation += (FootLocation + (AdjustedLocation - FootLocation).GetSafeNormal() * FootDistances[FootIndex]) * PerFootWeight;
		}

		const double PreviousAdjustment = Adjustment;
		Adjustment = (IdealLocation - PelvisLocation) | Axis;
		if (FMath::Abs(Adjustment - PreviousAdjustment) <= Solver.PelvisAdjustmentErrorTolerance)
		{
			break;
		}
	}

	// The spring is the solver's vector spring.
	// Its output is projected again, so a change of axis does not leave the pelvis off it.
	Solver.PelvisAdjustmentInterp.Update(Axis * Adjustment, DeltaTime);
	const double SmoothedAdjustment = (Solver.PelvisAdjustmentInterp.GetPosition() | Axis) * Solver.PelvisAdjustmentInterpAlpha;
	const double MaxDistance = FMath::Max(Solver.PelvisAdjustmentMaxDistance, 0.0);
	return PelvisLocation + Axis * FMath::Clamp(SmoothedAdjustment, -MaxDistance, MaxDistance);
}

FVector GetPlanarVelocityAtTime(const FTransformTrajectory& Trajectory, float Time, const FVector& Up)
{
	const float FirstTime = Trajectory.Samples[0].TimeInSeconds;
	const float LastTime = Trajectory.Samples.Last().TimeInSeconds;
	// The window slides to stay inside the samples, so a time past either end still measures the nearest motion.
	const float WindowLength = FMath::Min(2.0f * VelocityHalfWindowSeconds, LastTime - FirstTime);
	const float StartTime = FMath::Clamp(Time - VelocityHalfWindowSeconds, FirstTime, LastTime - WindowLength);
	const float EndTime = StartTime + WindowLength;
	if (WindowLength <= UE_KINDA_SMALL_NUMBER)
	{
		return FVector::ZeroVector;
	}

	const FVector Delta = Trajectory.GetSampleAtTime(EndTime).Position - Trajectory.GetSampleAtTime(StartTime).Position;
	return FVector::VectorPlaneProject(Delta, Up) / (EndTime - StartTime);
}

float ComputeCurvature(const FTransformTrajectory& Trajectory, float HalfWindow, const FVector& Up, float MinSpeed)
{
	const float FirstTime = Trajectory.Samples[0].TimeInSeconds;
	float StartTime = -HalfWindow;
	if (FirstTime > -0.5f * HalfWindow)
	{
		// Too little history to center the window on the current sample, so look ahead instead.
		StartTime = 0.0f;
	}

	// The window slides to stay inside the samples, so a trajectory with history but no future measures the history.
	const float LastTime = Trajectory.Samples.Last().TimeInSeconds;
	const float WindowLength = FMath::Min(2.0f * HalfWindow, LastTime - FirstTime);
	StartTime = FMath::Clamp(StartTime, FirstTime, LastTime - WindowLength);
	const float MidTime = StartTime + 0.5f * WindowLength;
	const float EndTime = StartTime + WindowLength;
	if (WindowLength <= UE_KINDA_SMALL_NUMBER)
	{
		return 0.0f;
	}

	const FVector Start = Trajectory.GetSampleAtTime(StartTime).Position;
	const FVector Mid = Trajectory.GetSampleAtTime(MidTime).Position;
	const FVector End = Trajectory.GetSampleAtTime(EndTime).Position;

	const FVector FirstChord = FVector::VectorPlaneProject(Mid - Start, Up);
	const FVector SecondChord = FVector::VectorPlaneProject(End - Mid, Up);
	const float FirstLength = FirstChord.Size();
	const float SecondLength = SecondChord.Size();
	const float EndsDistance = FVector::VectorPlaneProject(End - Start, Up).Size();
	if (FirstLength <= UE_KINDA_SMALL_NUMBER || SecondLength <= UE_KINDA_SMALL_NUMBER || EndsDistance <= UE_KINDA_SMALL_NUMBER)
	{
		return 0.0f;
	}

	// Turning in place has no usable radius.
	if ((FirstLength + SecondLength) / (EndTime - StartTime) <= MinSpeed)
	{
		return 0.0f;
	}

	const FVector FirstDirection = FirstChord / FirstLength;
	const FVector SecondDirection = SecondChord / SecondLength;
	const float SinTurn = (FirstDirection ^ SecondDirection) | Up;
	return 2.0f * SinTurn / EndsDistance;
}

float ApplyMinTurnRadius(float Curvature, float MinTurnRadius)
{
	if (!FMath::IsFinite(Curvature))
	{
		return 0.0f;
	}
	return FMath::Clamp(Curvature, -1.0f / MinTurnRadius, 1.0f / MinTurnRadius);
}

FTransform GetComponentTransform(const TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex)
{
	return GetComponentTransformBelow(LocalTransforms, BoneSet, BoneIndex, FAttributeSetIndex(), FTransform::Identity);
}

FTransform GetComponentTransformBelow(const TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex,
	FAttributeSetIndex AncestorIndex, const FTransform& AncestorComponentTransform)
{
	FTransform Result = LocalTransforms.GetValue(BoneIndex).Value;
	for (FAttributeSetIndex ParentIndex = BoneSet.GetParentIndex(BoneIndex); ParentIndex.IsValid(); ParentIndex = BoneSet.GetParentIndex(ParentIndex))
	{
		if (ParentIndex == AncestorIndex)
		{
			return Result * AncestorComponentTransform;
		}
		Result = Result * LocalTransforms.GetValue(ParentIndex).Value;
	}
	return Result;
}

void SetComponentTransform(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex, const FTransform& ComponentTransform)
{
	SetComponentTransformUnder(LocalTransforms, BoneSet, BoneIndex, ComponentTransform, FAttributeSetIndex(), FTransform::Identity);
}

void SetComponentTransformUnder(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, const FTypedSetSchema& BoneSet, FAttributeSetIndex BoneIndex,
	const FTransform& ComponentTransform, FAttributeSetIndex KnownParentIndex, const FTransform& KnownParentComponentTransform)
{
	const FAttributeSetIndex ParentIndex = BoneSet.GetParentIndex(BoneIndex);
	FTransform ParentComponentTransform = FTransform::Identity;
	if (ParentIndex.IsValid())
	{
		ParentComponentTransform = ParentIndex == KnownParentIndex ? KnownParentComponentTransform : GetComponentTransform(LocalTransforms, BoneSet, ParentIndex);
	}

	FTransform LocalTransform = ComponentTransform.GetRelativeTransform(ParentComponentTransform);
	LocalTransform.NormalizeRotation();

	// A non-finite bone from upstream leaves this bone as it was rather than writing it into the pose.
	if (!ensureMsgf(!LocalTransform.ContainsNaN(), TEXT("Locomotion Warping computed a non-finite local transform. Leaving the bone unchanged.")))
	{
		return;
	}
	LocalTransforms.SetValue(BoneIndex, FBoneTransformAnimationAttribute{ LocalTransform });
}

void TurnLocalBoneAboutComponentAxis(TBoundValueMap<FBoneTransformAnimationAttribute>& LocalTransforms, FAttributeSetIndex BoneIndex, const FQuat& ComponentRotation, const FVector& Axis,
	float AngleRad)
{
	const FVector LocalRotationAxis = ComponentRotation.UnrotateVector(Axis);
	FTransform BoneTransform = LocalTransforms.GetValue(BoneIndex).Value;
	BoneTransform.SetRotation(BoneTransform.GetRotation() * FQuat(LocalRotationAxis, AngleRad));
	BoneTransform.NormalizeRotation();
	LocalTransforms.SetValue(BoneIndex, FBoneTransformAnimationAttribute{ BoneTransform });
}

bool IsBoneChildOf(FAttributeSetIndex ChildIndex, FAttributeSetIndex ParentIndex, const FTypedSetSchema& BoneSet)
{
	for (FAttributeSetIndex CurrentIndex = ChildIndex; CurrentIndex.IsValid(); CurrentIndex = BoneSet.GetParentIndex(CurrentIndex))
	{
		if (CurrentIndex == ParentIndex)
		{
			return true;
		}
	}
	return false;
}

FAttributeSetIndex FindRootChildAncestor(FAttributeSetIndex BoneIndex, const FTypedSetSchema& BoneSet)
{
	const FAttributeSetIndex RootBoneIndex(0);
	for (FAttributeSetIndex CurrentIndex = BoneIndex; CurrentIndex.IsValid(); CurrentIndex = BoneSet.GetParentIndex(CurrentIndex))
	{
		if (BoneSet.GetParentIndex(CurrentIndex) == RootBoneIndex)
		{
			return CurrentIndex;
		}
	}
	return FAttributeSetIndex();
}

void InitializeSpineBones(TArray<FSpineBone, TInlineAllocator<16>>& OutSpineBones, TConstArrayView<FName> SpineBoneNames, const FTypedSetSchema& BoneSet)
{
	OutSpineBones.Reset();
	for (const FName SpineBoneName : SpineBoneNames)
	{
		const FAttributeSetIndex BoneIndex = BoneSet.FindIndex(SpineBoneName);
		if (BoneIndex.IsValid())
		{
			OutSpineBones.Add({ BoneIndex, 0.0f });
		}
	}
	OutSpineBones.Sort([](const FSpineBone& A, const FSpineBone& B) { return A.BoneIndex < B.BoneIndex; });

	TArray<int32, TInlineAllocator<16>> IndicesToUpdate;
	for (int32 Index = OutSpineBones.Num() - 1; Index >= 0; --Index)
	{
		if (OutSpineBones[Index].Weight != 0.0f)
		{
			continue;
		}

		// Share what the bone's weighted ancestors left over between it and its unweighted ancestors.
		IndicesToUpdate.Reset();
		IndicesToUpdate.Add(Index);
		float ExistingWeight = 0.0f;
		for (int32 ParentIndex = Index - 1; ParentIndex >= 0; --ParentIndex)
		{
			if (IsBoneChildOf(OutSpineBones[Index].BoneIndex, OutSpineBones[ParentIndex].BoneIndex, BoneSet))
			{
				if (OutSpineBones[ParentIndex].Weight > 0.0f)
				{
					ExistingWeight += OutSpineBones[ParentIndex].Weight;
				}
				else
				{
					IndicesToUpdate.Add(ParentIndex);
				}
			}
		}

		const float IndividualWeight = (1.0f - ExistingWeight) / static_cast<float>(IndicesToUpdate.Num());
		for (const int32 UpdateIndex : IndicesToUpdate)
		{
			OutSpineBones[UpdateIndex].Weight = IndividualWeight;
		}
	}
}
}
