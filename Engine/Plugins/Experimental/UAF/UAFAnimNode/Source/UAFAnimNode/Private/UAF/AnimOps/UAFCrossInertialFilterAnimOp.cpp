// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UAF/AnimOps/UAFCrossInertialFilterAnimOp.h"

#include "Containers/ArrayView.h"
#include "HAL/PlatformMisc.h"
#include "Math/Color.h"
#include "Math/SpringMath.h"
#include "Math/UnrealMathUtility.h"
#include "Serialization/Archive.h"
#include "UAF/AnimNodeCore/UAFAnimNodeTrace.h"
#include "UAF/AnimOpCore/UAFAnimOpValueEvaluator.h"
#include "UAF/Attributes/AttributeSetIndex.h"
#include "UAF/Attributes/EngineAttributes.h"
#include "UAF/Attributes/TypedSetSchema.h"
#include "UAF/Attributes/UAFAttributeSchema.h"
#include "UAF/Math/VQSTransform.h"
#include "UAF/Math/VQVTransform.h"
#include "UAF/ValueRuntime/BoneTransformType.h"
#include "UAF/ValueRuntime/BoundValueMap.h"
#include "UAF/ValueRuntime/PoseValueBundle.h"
#include "UAF/ValueRuntime/ValueSpace.h"

namespace UE::UAF::CrossInertialFilterAnimOp::Private
{
	// Replaces each source bone with the target plus the spring offset, in place.
	// VelocityHalfDamping scales each spring velocity before and after the CriticalSpringDamper call.
	// Splitting the damping around the call makes a hitch change the result less.
	// In the infinite smoothing time limit, the offset then advances by exactly the integral of the damped velocity.
	template<class TransformType>
	static void FilterBones(
		TBoundValueMap<FBoneTransformAnimationAttribute>& SourceBones,
		const TBoundValueMap<FBoneTransformAnimationAttribute>& TargetBones,
		float DeltaTime,
		float SmoothingTime,
		float VelocityHalfDamping,
		uint32 EvaluationCount,
		TArrayView<FVector3f> TranslationOffsets,
		TArrayView<FVector3f> TranslationVelocities,
		TArrayView<FVector3f> RotationOffsets,
		TArrayView<FVector3f> RotationVelocities,
		TArrayView<FVector3f> RotationDifferences,
		TArrayView<FVector3f> ScaleOffsets,
		TArrayView<FVector3f> ScaleVelocities,
		TArrayView<uint32> LastEvaluations,
		TBitArray<>& VelocitiesInitialized)
	{
		using QuatType = typename TransformType::QuatType;
		using Vector3Type = typename TransformType::Vector3Type;
		using ScalarType = typename TransformType::ScalarType;

		const FTypedSetSchema& BoneSet = TargetBones.GetTypedSet();
		const int32 NumBones = TargetBones.Num();
		TransformType* SourceTransforms = SourceBones.GetData<TransformType>();
		const TransformType* TargetTransforms = TargetBones.GetData<TransformType>();

		for (FAttributeSetIndex SetIndex(0); SetIndex < NumBones; ++SetIndex)
		{
			TransformType& Source = SourceTransforms[SetIndex.GetInt()];
			const TransformType& Target = TargetTransforms[SetIndex.GetInt()];
			const QuatType TargetRotation = Target.GetRotation();

			const int32 BoneIndex = BoneSet.GetBindingIndex(SetIndex).GetInt();
			FVector3f& TranslationOffset = TranslationOffsets[BoneIndex];
			FVector3f& RotationOffset = RotationOffsets[BoneIndex];
			FVector3f& ScaleOffset = ScaleOffsets[BoneIndex];
			FVector3f& PreviousRotationDifference = RotationDifferences[BoneIndex];

			const bool bFilteredInPreviousEvaluation = LastEvaluations[BoneIndex] + 1 == EvaluationCount;
			LastEvaluations[BoneIndex] = EvaluationCount;

			const FVector3f TranslationDifference = FVector3f(Source.GetTranslation() - Target.GetTranslation());
			const FVector3f ScaleDifference = FVector3f(Vector3Type(Source.GetScale() - Target.GetScale()));
			FVector3f RotationDifference = FVector3f((Source.GetRotation() * TargetRotation.Inverse()).GetShortestArcWith(QuatType::Identity).ToRotationVector());

			if (!bFilteredInPreviousEvaluation)
			{
				// The offsets snap to the difference, so the filtered source equals the source.
				// A bone that returns after a LOD change also snaps, because its state is stale.
				TranslationOffset = TranslationDifference;
				RotationOffset = RotationDifference;
				ScaleOffset = ScaleDifference;
				PreviousRotationDifference = RotationDifference;
				VelocitiesInitialized[BoneIndex] = false;
			}
			else
			{
				// The shortest arc flips axis when the difference passes 180 degrees, and wraps when it passes a full turn.
				// The equivalent rotation vector nearest the previous difference keeps the spring goal continuous.
				// The spring offset can lag the difference by more than half a turn, so it cannot pick the winding.
				const float RotationAngle = RotationDifference.Size();
				const FVector3f RotationAxis = RotationAngle > UE_SMALL_NUMBER ? RotationDifference / RotationAngle : PreviousRotationDifference.GetSafeNormal();
				const float Turns = FMath::RoundToFloat(((PreviousRotationDifference | RotationAxis) - RotationAngle) / UE_TWO_PI);
				RotationDifference += RotationAxis * (Turns * UE_TWO_PI);

				// Near a full turn the shortest arc is close to the identity, and its axis can swing between evaluations.
				// The nearest equivalent rotation vector then jumps by about a turn, though the rotation barely changed.
				// Rewinding the offset by whole turns about its own axis keeps its rotation and brings it next to the new goal.
				if ((RotationDifference - PreviousRotationDifference).SizeSquared() > FMath::Square(UE_PI))
				{
					const float OffsetAngle = RotationOffset.Size();
					if (OffsetAngle > UE_SMALL_NUMBER)
					{
						const FVector3f OffsetAxis = RotationOffset / OffsetAngle;
						const float OffsetTurns = FMath::RoundToFloat(((RotationDifference | OffsetAxis) - OffsetAngle) / UE_TWO_PI);
						RotationOffset += OffsetAxis * (OffsetTurns * UE_TWO_PI);
					}
				}
				PreviousRotationDifference = RotationDifference;
			}

			if (bFilteredInPreviousEvaluation && DeltaTime > UE_SMALL_NUMBER)
			{
				// The velocity of the difference is unknown until a second pose arrives.
				// The change over the first step estimates it, which keeps the output velocity continuous with the source.
				FVector3f& TranslationVelocity = TranslationVelocities[BoneIndex];
				FVector3f& RotationVelocity = RotationVelocities[BoneIndex];
				FVector3f& ScaleVelocity = ScaleVelocities[BoneIndex];

				if (!VelocitiesInitialized[BoneIndex])
				{
					TranslationVelocity = (TranslationDifference - TranslationOffset) / DeltaTime;
					RotationVelocity = (RotationDifference - RotationOffset) / DeltaTime;
					ScaleVelocity = (ScaleDifference - ScaleOffset) / DeltaTime;
					VelocitiesInitialized[BoneIndex] = true;
				}

				TranslationVelocity *= VelocityHalfDamping;
				RotationVelocity *= VelocityHalfDamping;
				ScaleVelocity *= VelocityHalfDamping;

				SpringMath::CriticalSpringDamper(TranslationOffset, TranslationVelocity, TranslationDifference, SmoothingTime, DeltaTime);
				SpringMath::CriticalSpringDamper(RotationOffset, RotationVelocity, RotationDifference, SmoothingTime, DeltaTime);
				SpringMath::CriticalSpringDamper(ScaleOffset, ScaleVelocity, ScaleDifference, SmoothingTime, DeltaTime);

				TranslationVelocity *= VelocityHalfDamping;
				RotationVelocity *= VelocityHalfDamping;
				ScaleVelocity *= VelocityHalfDamping;
			}

			const QuatType FilteredRotation = QuatType::MakeFromRotationVector(Vector3Type(RotationOffset)) * TargetRotation;
			const Vector3Type FilteredTranslation = Target.GetTranslation() + Vector3Type(TranslationOffset);

			if constexpr (TransformType::bIsScaleUniform)
			{
				Source = TransformType(FilteredRotation, FilteredTranslation, Target.GetScale() + ScalarType(ScaleOffset.X));
			}
			else
			{
				Source = TransformType(FilteredRotation, FilteredTranslation, Target.GetScale() + Vector3Type(ScaleOffset));
			}
		}
	}

	using FFilterBonesFun = decltype(&FilterBones<FVQSTransformf>);

	// Indexed by EBoneTransformType.
	static const FFilterBonesFun FilterBonesFunMap[NUM_BONE_TRANSFORM_TYPES] =
	{
		&FilterBones<FVQSTransformf>,
		&FilterBones<FVQSTransformd>,
		&FilterBones<FVQVTransformf>,
		&FilterBones<FVQVTransformd>,
	};
}

void FUAFCrossInertialFilterAnimOp::ResetBoneSprings(int32 NumBones)
{
	TranslationOffsets.Init(FVector3f::ZeroVector, NumBones);
	TranslationVelocities.Init(FVector3f::ZeroVector, NumBones);
	RotationOffsets.Init(FVector3f::ZeroVector, NumBones);
	RotationVelocities.Init(FVector3f::ZeroVector, NumBones);
	RotationDifferences.Init(FVector3f::ZeroVector, NumBones);
	ScaleOffsets.Init(FVector3f::ZeroVector, NumBones);
	ScaleVelocities.Init(FVector3f::ZeroVector, NumBones);
	LastEvaluations.Init(0, NumBones);
	VelocitiesInitialized.Init(false, NumBones);
}

FUAFCrossInertialFilterAnimOp::FUAFCrossInertialFilterAnimOp()
	: UE::UAF::FUAFAnimOp(2, 1)
{
	InitializeAs<FUAFCrossInertialFilterAnimOp>();
}

void FUAFCrossInertialFilterAnimOp::SetBlendTime(float InBlendTime)
{
	BlendTime = FMath::Max(InBlendTime, UE_SMALL_NUMBER);
}

void FUAFCrossInertialFilterAnimOp::SetSmoothingTime(float InSmoothingTime)
{
	SmoothingTime = FMath::Max(InSmoothingTime, 0.0f);
}

void FUAFCrossInertialFilterAnimOp::Advance(float DeltaTime)
{
	const float ClampedDeltaTime = FMath::Max(DeltaTime, 0.0f);
	PendingDeltaTime += ClampedDeltaTime;
	TimeElapsed += ClampedDeltaTime;
}

void FUAFCrossInertialFilterAnimOp::NetSerialize(FArchive& Ar)
{
	UE::UAF::FUAFAnimOp::NetSerialize(Ar);

	// The spring state depends on the evaluated pose and LOD, which can differ between machines, and it grows with the bone count.
	// Snapshots leave it out, so a restored op restarts its springs from the current difference.
	Ar << BlendTime;
	Ar << SmoothingTime;
	Ar << TimeElapsed;
	Ar << PendingDeltaTime;

	if (Ar.IsLoading())
	{
		ResetBoneSprings(0);
		StateBoneSet = nullptr;
		StateAttributeSchema.Reset();
	}
}

void FUAFCrossInertialFilterAnimOp::EvaluateValues(UE::UAF::FUAFAnimOpValueEvaluator& Evaluator)
{
	SCOPED_NAMED_EVENT(AnimOp_CrossInertialFilter, FColor::Blue);

	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "BlendTime", BlendTime);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "SmoothingTime", SmoothingTime);
	UAF_TRACE_ANIM_VALUE(Evaluator.DebugContext, GetDebugInstanceId(), "TimeElapsed", TimeElapsed);

	const float DeltaTime = PendingDeltaTime;
	PendingDeltaTime = 0.0f;

	// Every evaluation counts, so an evaluation that skips the springs makes the bones snap on the next one.
	++EvaluationCount;

	UE::UAF::FPoseValueBundleCoWRef InputRefB = Evaluator.GetEvaluationStack().Pop();
	UE::UAF::FPoseValueBundleCoWRef InputRefA = Evaluator.GetEvaluationStack().Pop();

	const UE::UAF::FPoseValueBundle& ConstInputA = InputRefA.Get();
	const UE::UAF::FPoseValueBundle& InputB = InputRefB.Get();
	const UE::UAF::TBoundValueMap<FBoneTransformAnimationAttribute>* TargetBones = InputB.FindBoneTransforms();
	const UE::UAF::TBoundValueMap<FBoneTransformAnimationAttribute>* ConstSourceBones = ConstInputA.FindBoneTransforms();

	// A zero smoothing time leaves the source unchanged.
	// Differences between additive poses mean nothing, and differences across value spaces need a conversion the cross fade already does.
	// The filter reads both inputs by the same set index, so they must share a named set.
	const bool bFilterBones = SmoothingTime >= UE_SMALL_NUMBER && ConstSourceBones && TargetBones && !ConstInputA.IsAdditive()
		&& &ConstInputA.GetNamedSet() == &InputB.GetNamedSet() && ConstInputA.GetValueSpace() == InputB.GetValueSpace()
		&& ConstSourceBones->GetTransformType() == TargetBones->GetTransformType();

	if (bFilterBones)
	{
		const UE::UAF::FTypedSetSchema* LOD0BoneSet = TargetBones->GetTypedSet().AtLOD(0);
		check(LOD0BoneSet);
		const UUAFAttributeSchema* AttributeSchema = LOD0BoneSet->GetAttributeSchema();
		if (LOD0BoneSet != StateBoneSet || StateAttributeSchema.Get() != AttributeSchema || InputB.GetValueSpace() != StateValueSpace)
		{
			int32 NumStateBones = 0;
			for (UE::UAF::FAttributeSetIndex SetIndex(0); SetIndex < LOD0BoneSet->Num(); ++SetIndex)
			{
				NumStateBones = FMath::Max(NumStateBones, LOD0BoneSet->GetBindingIndex(SetIndex).GetInt() + 1);
			}

			// Reset bones have never been filtered, so every bone snaps.
			ResetBoneSprings(NumStateBones);
			StateBoneSet = LOD0BoneSet;
			StateAttributeSchema = AttributeSchema;
			StateValueSpace = InputB.GetValueSpace();
		}

		float VelocityHalfDamping = 1.0f;
		if (DeltaTime > UE_SMALL_NUMBER)
		{
			// Extra damping of 4 / (BlendTime + 2t) scales the velocity by the square of this ratio over the step.
			// Without it, the infinite smoothing time limit overshoots much more than cubic inertialization does.
			const float StartTime = FMath::Clamp(TimeElapsed - DeltaTime, 0.0f, BlendTime);
			const float EndTime = FMath::Clamp(TimeElapsed, 0.0f, BlendTime);
			VelocityHalfDamping = (BlendTime + 2.0f * StartTime) / (BlendTime + 2.0f * EndTime);
		}

		// Getting write access copies on write when the source is shared, so the target is unaffected.
		UE::UAF::TBoundValueMap<FBoneTransformAnimationAttribute>* SourceBones = InputRefA.GetMutable().FindBoneTransforms();
		check(SourceBones);

		(*UE::UAF::CrossInertialFilterAnimOp::Private::FilterBonesFunMap[static_cast<int32>(TargetBones->GetTransformType())])(
			*SourceBones,
			*TargetBones,
			DeltaTime,
			SmoothingTime,
			VelocityHalfDamping,
			EvaluationCount,
			TranslationOffsets,
			TranslationVelocities,
			RotationOffsets,
			RotationVelocities,
			RotationDifferences,
			ScaleOffsets,
			ScaleVelocities,
			LastEvaluations,
			VelocitiesInitialized);
	}

	Evaluator.GetEvaluationStack().Push(MoveTemp(InputRefA));
}
