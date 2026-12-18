// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "AlphaBlend.h"
#include "EngineLogs.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Math/SpringMath.h"
#include "Misc/MemStack.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "StructUtils/InstancedStruct.h"
#include "UAF/AnimNodeCore/UAFAnimNode.h"
#include "UAF/AnimNodeCore/UAFAnimNodeReferenceCollector.h"
#include "UAF/AnimNodeCore/UAFAnimNodeSerialization.h"
#include "UAF/AnimNodeCore/UAFAnimNodeUpdate.h"
#include "UAF/AnimNodeCore/UAFNetArchive.h"
#include "UAF/AnimNodes/UAFCrossInertialBlendTransitionNode.h"
#include "UAF/AnimNodes/UAFNullPoseNode.h"
#include "UAF/AnimNodes/UAFSequencePlayerNode.h"
#include "UAF/AnimOpCore/UAFAnimOpTuple.h"
#include "UAF/AnimOpCore/UAFAnimOpValueEvaluator.h"
#include "UAF/AnimOps/UAFBlendTwoAnimOp.h"
#include "UAF/AnimOps/UAFCrossInertialFilterAnimOp.h"
#include "UAF/AnimOps/UAFLoadPoseAnimOp.h"
#include "UAF/AnimOps/UAFStorePoseAnimOp.h"
#include "UAF/Attributes/EngineAttributes.h"
#include "UAF/ValueRuntime/BoneTransformType.h"
#include "UAF/ValueRuntime/PoseValueBundle.h"
#include "UAF/ValueRuntime/Transformers/BoneSpace.h"
#include "UAFAssetParameterOverrideTestUtils.h"
#include "UAFPerValueBlendTestFixture.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace UE::UAF::Tests::CrossInertialBlend
{
	using namespace UE::UAF::Tests::PerValueBlend;

	constexpr float DeltaTime = 1.0f / 30.0f;

	// Every bone gets Transform, stored as TransformType.
	FPoseValueBundleStack MakePose(const FPerValueEvaluatorFixture& Fixture, const FTransform& Transform, EBoneTransformType TransformType = DEFAULT_BONE_TRANSFORM_TYPE)
	{
		FPoseValueBundleStack Pose(Fixture.Evaluator->GetActiveNamedSet());
		FPoseValueBundle::FInitParams InitParams;
		InitParams.TransformType = TransformType;
		Pose.InitPoseWithValueSpace(FValueSpace(EValueSpaceType::Local), InitParams);

		TBoundValueMap<FBoneTransformAnimationAttribute>* BoneTransforms = Pose.FindBoneTransforms();
		REQUIRE(BoneTransforms != nullptr);
		REQUIRE(BoneTransforms->GetTransformType() == TransformType);

		FBoneTransformAnimationAttribute BoneTransform;
		BoneTransform.Value = Transform;
		for (FAttributeSetIndex SetIndex(0); SetIndex < BoneTransforms->Num(); ++SetIndex)
		{
			BoneTransforms->SetValue(SetIndex, BoneTransform);
		}
		return Pose;
	}

	FTransform BlendSpine(FPerValueEvaluatorFixture& Fixture, FUAFAnimOp& Op, const FTransform& Source, const FTransform& Target, EBoneTransformType TransformType = DEFAULT_BONE_TRANSFORM_TYPE)
	{
		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, FPoseValueBundleCoWRef::MakeFrom(MakePose(Fixture, Source, TransformType)), FPoseValueBundleCoWRef::MakeFrom(MakePose(Fixture, Target, TransformType)));
		return GetBoneTransform(OutputRef.Get(), SpineBoneName);
	}

	void SetupCrossFadeOp(FUAFBlendTwoAnimOp& Op, float TargetWeight)
	{
		Op.SetBlendOption(EAlphaBlendOption::Linear);
		Op.SetInterpolationAlpha(TargetWeight);
	}

	FTransform CrossFadeSpine(FPerValueEvaluatorFixture& Fixture, const FTransform& Source, const FTransform& Target, float TargetWeight)
	{
		FUAFBlendTwoAnimOp CrossFadeOp;
		SetupCrossFadeOp(CrossFadeOp, TargetWeight);
		return BlendSpine(Fixture, CrossFadeOp, Source, Target);
	}

	// Runs the filter op and a linear cross fade on a stored copy of the target, as the transition node does.
	struct FCrossInertialBlendOps
	{
		FCrossInertialBlendOps()
		{
			AnimOps.Get<0>().SetPoseSnapshot(&Target);
			AnimOps.Get<1>().SetPoseSnapshot(&Target);
			AnimOps.Get<3>().SetPoseSnapshot(&Target);
			AnimOps.Get<4>().SetBlendOption(EAlphaBlendOption::Linear);
		}

		// The ops point at the target snapshot in this object.
		FCrossInertialBlendOps(const FCrossInertialBlendOps&) = delete;
		FCrossInertialBlendOps& operator=(const FCrossInertialBlendOps&) = delete;

		void SetBlendTime(float BlendTime)
		{
			AnimOps.Get<2>().SetBlendTime(BlendTime);
		}

		void SetSmoothingTime(float SmoothingTime)
		{
			AnimOps.Get<2>().SetSmoothingTime(SmoothingTime);
		}

		void SetTargetWeight(float TargetWeight)
		{
			AnimOps.Get<4>().SetInterpolationAlpha(TargetWeight);
		}

		void Advance(float InDeltaTime)
		{
			AnimOps.Get<2>().Advance(InDeltaTime);
		}

		void NetSerialize(FArchive& Ar)
		{
			AnimOps.Get<2>().NetSerialize(Ar);
		}

		operator FUAFAnimOp&()
		{
			return AnimOps;
		}

		FPoseValueBundleSnapshot Target;
		TUAFAnimOpTuple<FUAFStorePoseAnimOp, FUAFLoadPoseAnimOp, FUAFCrossInertialFilterAnimOp, FUAFLoadPoseAnimOp, FUAFBlendTwoAnimOp> AnimOps;
	};

	// The transform changes in translation, rotation and scale over time, and differs between phases.
	FTransform MakeMovingTransform(float Time, float Phase)
	{
		return FTransform(
			FQuat(FVector(0.0, 0.0, 1.0), Phase + 2.0 * Time),
			FVector(10.0 * FMath::Sin(3.0 * Time + Phase), 5.0 * Time, Phase),
			FVector(1.0 + 0.2 * FMath::Sin(Time + Phase)));
	}

	// Smoothing time of the desc's default scale at a blend time of one second.
	constexpr float DefaultSmoothingTime = UE::UAF::FCrossInertialBlendTransitionNode::SmoothingTimePerDuration;

	// Smoothing time far longer than the blend time, so the springs barely pull the offsets.
	constexpr float LongSmoothingTime = 2.e3f;

	// Smoothing time that turns the op into a cross fade.
	constexpr float ZeroSmoothingTime = 0.0f;

	// Blend time shorter than the default of one second.
	constexpr float HalfSecondBlendTime = 0.5f;

	// Duration short enough for a few updates to complete the transition.
	constexpr float ShortDuration = 0.05f;

	// Duration of the transitions that the node tests make.
	constexpr float TransitionDuration = 1.0f;

	// Smoothing time scale that turns the transition into a cross fade.
	constexpr float ZeroSmoothingTimeScale = 0.0f;

	// Smoothing time scale of the desc's default.
	constexpr float DefaultSmoothingTimeScale = 1.0f;

	// The part of a transform that one of the three springs filters.
	enum class ESpringChannel : uint8
	{
		Translation,
		Rotation,
		Scale,
	};

	// A transform that differs from the identity by Value in Channel only.
	FTransform MakeChannelTransform(ESpringChannel Channel, double Value)
	{
		switch (Channel)
		{
		case ESpringChannel::Rotation:
			return FTransform(FQuat(FVector(0.0, 0.0, 1.0), Value));
		case ESpringChannel::Scale:
			return FTransform(FQuat::Identity, FVector::ZeroVector, FVector(1.0 + Value));
		default:
			return FTransform(FVector(Value, 0.0, 0.0));
		}
	}

	// Reads back the value MakeChannelTransform puts in Channel.
	double ReadChannel(ESpringChannel Channel, const FTransform& Transform)
	{
		switch (Channel)
		{
		case ESpringChannel::Rotation:
			return Transform.GetRotation().ToRotationVector().Z;
		case ESpringChannel::Scale:
			return Transform.GetScale3D().X - 1.0;
		default:
			return Transform.GetTranslation().X;
		}
	}

	void SetupOp(FCrossInertialBlendOps& Op, float SmoothingTime, float BlendTime = 1.0f)
	{
		Op.SetBlendTime(BlendTime);
		Op.SetSmoothingTime(SmoothingTime);
	}

	// Blends moving inputs for NumSteps frames, so the springs are running and the output differs from the cross fade.
	void RunMovingBlend(FPerValueEvaluatorFixture& Fixture, FCrossInertialBlendOps& Op, int32 NumSteps)
	{
		for (int32 Step = 0; Step < NumSteps; ++Step)
		{
			if (Step > 0)
			{
				Op.Advance(DeltaTime);
			}
			const FTransform Discarded = BlendSpine(Fixture, Op, MakeMovingTransform(Step * DeltaTime, 0.0f), MakeMovingTransform(Step * DeltaTime, 1.0f));
		}
	}

	FPoseValueBundleCoWRef MakeInput(const FPerValueEvaluatorFixture& Fixture, const FTransform& Transform, const FValueSpace& Space)
	{
		FPoseValueBundleStack Pose = MakePose(Fixture, Transform);
		if (Space.IsAdditive())
		{
			Pose.SetValueSpace(Space);
		}
		else if (Space == FValueSpace(EMixedSpaceFlags::MeshRotation))
		{
			Transformers::FBoneSpace::LocalToMeshRotation(Pose, Pose);
		}
		return FPoseValueBundleCoWRef::MakeFrom(MoveTemp(Pose));
	}

	FPoseValueBundleCoWRef MakeEmptyInput(const FPerValueEvaluatorFixture& Fixture)
	{
		return FPoseValueBundleCoWRef::MakeFrom(FPoseValueBundleStack(Fixture.Evaluator->GetActiveNamedSet()));
	}

	TArray<uint8> SaveToBuffer(FUAFAnimNode& Node)
	{
		TArray<uint8> Buffer;
		FUAFNetArchive Writer(Buffer, true);
		SaveAnimNodeState(Writer, Node);
		return Buffer;
	}
}

using namespace UE::UAF;
using namespace UE::UAF::Tests::PerValueBlend;
using namespace UE::UAF::Tests::CrossInertialBlend;

TEST_CASE("CrossInertialBlendOps.ZeroSmoothingTimeMatchesCrossFade", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FCrossInertialBlendOps Op;
	SetupOp(Op, ZeroSmoothingTime, HalfSecondBlendTime);

	for (int32 Step = 0; Step < 15; ++Step)
	{
		const float Time = Step * DeltaTime;
		const float TargetWeight = Time / 0.5f;
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		Op.SetTargetWeight(TargetWeight);

		const FTransform Source = MakeMovingTransform(Time, 0.0f);
		const FTransform Target = MakeMovingTransform(Time, 1.0f);
		CHECK(BlendSpine(Fixture, Op, Source, Target).Equals(CrossFadeSpine(Fixture, Source, Target, TargetWeight), 1.e-3));
	}
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.EvaluationWithoutAdvanceHoldsTheOffsets", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	const FTransform Source0(FVector(1.0, 2.0, 3.0));
	const FTransform Target0(FVector(4.0, 0.0, -1.0));
	CHECK(BlendSpine(Fixture, Op, Source0, Target0).Equals(Source0, 1.e-5));

	// Without a time step the springs hold the first difference, so the output follows the target.
	const FTransform Source1(FVector(2.0, 2.0, 3.0));
	const FTransform Target1(FVector(6.0, 1.0, -1.0));
	const FTransform HeldOutput(Target1.GetTranslation() + Source0.GetTranslation() - Target0.GetTranslation());
	CHECK(BlendSpine(Fixture, Op, Source1, Target1).Equals(HeldOutput, 1.e-5));

	// A time step lets the springs move the offset towards the new difference.
	Op.Advance(DeltaTime);
	const FTransform Target2(FVector(8.0, 2.0, -1.0));
	const FTransform HeldOutput2(Target2.GetTranslation() + Source0.GetTranslation() - Target0.GetTranslation());
	CHECK_FALSE(BlendSpine(Fixture, Op, Source1, Target2).Equals(HeldOutput2, 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.StaticInputsMatchCrossFadeForAnySmoothingTime", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	float SmoothingTime = DefaultSmoothingTime;
	SECTION("Default smoothing time")
	{
	}

	SECTION("Long smoothing time")
	{
		SmoothingTime = LongSmoothingTime;
	}

	FCrossInertialBlendOps Op;
	SetupOp(Op, SmoothingTime);
	const FTransform Source = MakeMovingTransform(0.0f, 0.0f);
	const FTransform Target = MakeMovingTransform(0.0f, 1.0f);

	for (int32 Step = 0; Step < 10; ++Step)
	{
		const float TargetWeight = Step * 0.1f;
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		Op.SetTargetWeight(TargetWeight);
		CHECK(BlendSpine(Fixture, Op, Source, Target).Equals(CrossFadeSpine(Fixture, Source, Target, TargetWeight), 1.e-3));
	}
}

TEST_CASE("CrossInertialBlendOps.LongSmoothingTimePassesTargetMotionThrough", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// The target jumps once the spring velocities are set, and the source stays still.
	// A cross fade moves by the target weight times the jump, while a slow filter passes the whole jump through.
	const FTransform Source = FTransform::Identity;
	const FTransform TargetBefore = FTransform::Identity;
	const FTransform TargetAfter(FVector(10.0, 0.0, 0.0));

	FCrossInertialBlendOps CrossFadeLikeOp;
	SetupOp(CrossFadeLikeOp, ZeroSmoothingTime);
	FCrossInertialBlendOps SlowFilterOp;
	SetupOp(SlowFilterOp, LongSmoothingTime);
	CrossFadeLikeOp.SetTargetWeight(0.5f);
	SlowFilterOp.SetTargetWeight(0.5f);

	FVector CrossFadeLikeBefore = FVector::ZeroVector;
	FVector SlowFilterBefore = FVector::ZeroVector;
	for (int32 Step = 0; Step < 3; ++Step)
	{
		if (Step > 0)
		{
			CrossFadeLikeOp.Advance(DeltaTime);
			SlowFilterOp.Advance(DeltaTime);
		}
		CrossFadeLikeBefore = BlendSpine(Fixture, CrossFadeLikeOp, Source, TargetBefore).GetTranslation();
		SlowFilterBefore = BlendSpine(Fixture, SlowFilterOp, Source, TargetBefore).GetTranslation();
	}

	CrossFadeLikeOp.Advance(DeltaTime);
	SlowFilterOp.Advance(DeltaTime);
	const FVector CrossFadeLikeAfter = BlendSpine(Fixture, CrossFadeLikeOp, Source, TargetAfter).GetTranslation();
	const FVector SlowFilterAfter = BlendSpine(Fixture, SlowFilterOp, Source, TargetAfter).GetTranslation();

	CHECK((CrossFadeLikeAfter - CrossFadeLikeBefore).Equals(FVector(5.0, 0.0, 0.0), 1.e-3));
	CHECK((SlowFilterAfter - SlowFilterBefore).X == Catch::Approx(10.0).margin(0.1));
}

TEST_CASE("CrossInertialBlendOps.SmoothingTimeMatchesTheSpringClosedForm", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	ESpringChannel Channel = ESpringChannel::Translation;
	SECTION("Translation")
	{
		Channel = ESpringChannel::Translation;
	}

	SECTION("Rotation")
	{
		Channel = ESpringChannel::Rotation;
	}

	SECTION("Scale")
	{
		Channel = ESpringChannel::Scale;
	}

	// Two still frames leave the spring at rest, then the source jumps by one.
	// All weight stays on the source, so the output is the spring offset.
	constexpr float SmoothingTime = 0.1f;
	FCrossInertialBlendOps Op;
	SetupOp(Op, SmoothingTime, HalfSecondBlendTime);
	Op.SetTargetWeight(0.0f);

	const FTransform Discarded0 = BlendSpine(Fixture, Op, FTransform::Identity, FTransform::Identity);
	Op.Advance(DeltaTime);
	const FTransform Discarded1 = BlendSpine(Fixture, Op, FTransform::Identity, FTransform::Identity);
	Op.Advance(DeltaTime);
	const double Output = ReadChannel(Channel, BlendSpine(Fixture, Op, MakeChannelTransform(Channel, 1.0), FTransform::Identity));

	// A critically damped spring at rest with strength Y moves 1 - exp(-Y t) (1 + Y t) of the way to a unit step.
	// SpringMath approximates the exponential, so the margin covers that error.
	const double Strength = 2.0 / SmoothingTime;
	const double Expected = 1.0 - FMath::Exp(-Strength * DeltaTime) * (1.0 + Strength * DeltaTime);
	CHECK(Output == Catch::Approx(Expected).margin(2.e-3));
}

TEST_CASE("CrossInertialBlendOps.LongSmoothingTimeVelocityDecaysOverTheBlendTime", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	ESpringChannel Channel = ESpringChannel::Translation;
	double SourceSpeed = 10.0;
	SECTION("Translation")
	{
		Channel = ESpringChannel::Translation;
	}

	SECTION("Rotation")
	{
		Channel = ESpringChannel::Rotation;
		SourceSpeed = 1.0;
	}

	SECTION("Scale")
	{
		Channel = ESpringChannel::Scale;
		SourceSpeed = 1.0;
	}

	// The source moves for one step and then stops, and all weight stays on the source.
	// A slow filter keeps the first step velocity, damped by (BlendTime / (BlendTime + 2t))^2.
	constexpr float BlendTime = 1.0f;
	FCrossInertialBlendOps Op;
	SetupOp(Op, LongSmoothingTime, BlendTime);
	Op.SetTargetWeight(0.0f);

	const FTransform MovedSource = MakeChannelTransform(Channel, SourceSpeed * DeltaTime);
	const FTransform Discarded = BlendSpine(Fixture, Op, FTransform::Identity, FTransform::Identity);

	double ExpectedX = 0.0;
	double ExpectedVelocity = SourceSpeed;
	for (int32 Step = 1; Step <= 15; ++Step)
	{
		Op.Advance(DeltaTime);
		const double Output = ReadChannel(Channel, BlendSpine(Fixture, Op, MovedSource, FTransform::Identity));

		// The offset advances by the exact integral of the damped velocity, so the result does not depend on the step size.
		const double DampingRatio = (BlendTime + 2.0 * (Step - 1) * DeltaTime) / (BlendTime + 2.0 * Step * DeltaTime);
		ExpectedX += ExpectedVelocity * DeltaTime * DampingRatio;
		ExpectedVelocity *= FMath::Square(DampingRatio);
		CHECK(Output == Catch::Approx(ExpectedX).epsilon(1.e-3));
	}
}

TEST_CASE("CrossInertialBlendOps.FirstStepFollowsTheSourceVelocity", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// The source moves and the target stays still, and all weight stays on the source.
	// Without the first step velocity estimate the offset would start at rest, and the output would barely move.
	// The spring starts at the source velocity, damped over half the step, and lags the source.
	constexpr float BlendTime = 1.0f;
	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime, BlendTime);
	Op.SetTargetWeight(0.0f);

	const float SourceSpeed = 100.0f;
	const FVector Output0 = BlendSpine(Fixture, Op, FTransform::Identity, FTransform::Identity).GetTranslation();
	Op.Advance(DeltaTime);
	const FVector Output1 = BlendSpine(Fixture, Op, FTransform(FVector(SourceSpeed * DeltaTime, 0.0, 0.0)), FTransform::Identity).GetTranslation();

	const float VelocityHalfDamping = BlendTime / (BlendTime + 2.0f * DeltaTime);
	float ExpectedX = 0.0f;
	float ExpectedVelocity = SourceSpeed * VelocityHalfDamping;
	SpringMath::CriticalSpringDamper(ExpectedX, ExpectedVelocity, SourceSpeed * DeltaTime, DefaultSmoothingTime, DeltaTime);
	CHECK((Output1 - Output0).X == Catch::Approx(ExpectedX).margin(1.e-4));
	CHECK((Output1 - Output0).X < SourceSpeed * DeltaTime);
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.FilteredSourceStaysContinuousPastAFullTurn", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// The target turns at a constant rate against a still source, so the difference passes 180 degrees and then a full turn.
	// The filtered source turns at most about as fast as the target, and a spring goal that jumped by a turn would swing it much faster.
	// The cross fade after the filter takes the shortest way to the target, so only the filtered source is checked.
	constexpr double TurnRate = 4.0;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	FQuat PreviousRotation = FQuat::Identity;
	for (int32 Step = 0; Step < 60; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Target(FQuat(FVector(0.0, 0.0, 1.0), 2.5 + TurnRate * Step * DeltaTime));
		const FQuat Rotation = BlendSpine(Fixture, Op, FTransform::Identity, Target).GetRotation();
		if (Step > 0)
		{
			CHECK(Rotation.AngularDistance(PreviousRotation) < 1.5 * TurnRate * DeltaTime);
		}
		PreviousRotation = Rotation;
	}
}

TEST_CASE("CrossInertialBlendOps.EveryBoneTransformTypeGivesTheSameBlend", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	EBoneTransformType TransformType = EBoneTransformType::VQSf;
	SECTION("VQSf")
	{
	}

	SECTION("VQSd")
	{
		TransformType = EBoneTransformType::VQSd;
	}

	SECTION("VQVf")
	{
		TransformType = EBoneTransformType::VQVf;
	}

	// The moving transforms have uniform scale, so the uniform scale types store them without loss.
	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	FCrossInertialBlendOps DefaultTypeOp;
	SetupOp(DefaultTypeOp, DefaultSmoothingTime);

	for (int32 Step = 0; Step < 10; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
			DefaultTypeOp.Advance(DeltaTime);
		}
		Op.SetTargetWeight(Step * 0.1f);
		DefaultTypeOp.SetTargetWeight(Step * 0.1f);

		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FTransform Target = MakeMovingTransform(Step * DeltaTime, 1.0f);
		const FTransform Output = BlendSpine(Fixture, Op, Source, Target, TransformType);
		const FTransform DefaultTypeOutput = BlendSpine(Fixture, DefaultTypeOp, Source, Target);
		CHECK(Output.Equals(DefaultTypeOutput, 1.e-3));
		CHECK(Output.GetScale3D().X == Catch::Approx(DefaultTypeOutput.GetScale3D().X).margin(1.e-3));
	}
}

TEST_CASE("CrossInertialBlendOps.AccumulatesDeltaTimeAcrossUnevaluatedUpdates", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps TwoUpdatesOp;
	SetupOp(TwoUpdatesOp, DefaultSmoothingTime);
	FCrossInertialBlendOps OneUpdateOp;
	SetupOp(OneUpdateOp, DefaultSmoothingTime);
	TwoUpdatesOp.SetTargetWeight(0.3f);
	OneUpdateOp.SetTargetWeight(0.3f);

	const FTransform Source0 = MakeMovingTransform(0.0f, 0.0f);
	const FTransform Target0 = MakeMovingTransform(0.0f, 1.0f);
	CHECK(BlendSpine(Fixture, TwoUpdatesOp, Source0, Target0).Equals(BlendSpine(Fixture, OneUpdateOp, Source0, Target0), 1.e-3));

	TwoUpdatesOp.Advance(DeltaTime);
	TwoUpdatesOp.Advance(DeltaTime);
	OneUpdateOp.Advance(2.0f * DeltaTime);

	const FTransform Source1 = MakeMovingTransform(2.0f * DeltaTime, 0.0f);
	const FTransform Target1 = MakeMovingTransform(2.0f * DeltaTime, 1.0f);
	const FTransform TwoUpdatesOutput = BlendSpine(Fixture, TwoUpdatesOp, Source1, Target1);
	CHECK(TwoUpdatesOutput.Equals(BlendSpine(Fixture, OneUpdateOp, Source1, Target1), 1.e-4));
	CHECK_FALSE(TwoUpdatesOutput.Equals(CrossFadeSpine(Fixture, Source1, Target1, 0.3f), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.SkippedEvaluationRestartsTheSprings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// A bone that misses an evaluation, as after a LOD change, restarts from the current difference.
	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(0.3f);
	RunMovingBlend(Fixture, Op, 3);

	// A mesh rotation target leaves the bones unfiltered for one evaluation.
	Op.Advance(DeltaTime);
	const FPoseValueBundleCoWRef Discarded = Fixture.Blend(Op, MakeInput(Fixture, MakeMovingTransform(3.0f * DeltaTime, 0.0f), FValueSpace(EValueSpaceType::Local)),
		MakeInput(Fixture, MakeMovingTransform(3.0f * DeltaTime, 1.0f), FValueSpace(EMixedSpaceFlags::MeshRotation)));

	Op.Advance(DeltaTime);
	const FTransform Source = MakeMovingTransform(4.0f * DeltaTime, 0.0f);
	const FTransform Target = MakeMovingTransform(4.0f * DeltaTime, 1.0f);
	CHECK(BlendSpine(Fixture, Op, Source, Target).Equals(CrossFadeSpine(Fixture, Source, Target, 0.3f), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.ChangingSkeletonRestartsTheSprings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FPerValueEvaluatorFixture OtherFixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(0.3f);
	RunMovingBlend(Fixture, Op, 3);

	Op.Advance(DeltaTime);
	const FTransform Source = MakeMovingTransform(3.0f * DeltaTime, 0.0f);
	const FTransform Target = MakeMovingTransform(3.0f * DeltaTime, 1.0f);
	CHECK(BlendSpine(OtherFixture, Op, Source, Target).Equals(CrossFadeSpine(OtherFixture, Source, Target, 0.3f), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.ChangingRotationSpaceRestartsTheSprings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(0.3f);
	RunMovingBlend(Fixture, Op, 3);

	// Both inputs move into mesh rotation space, where the local offsets mean something else.
	// The springs restart from the new difference, so the filtered source equals the source and the output is the cross fade.
	Op.Advance(DeltaTime);
	FUAFBlendTwoAnimOp CrossFadeOp;
	SetupCrossFadeOp(CrossFadeOp, 0.3f);
	const FTransform Source = MakeMovingTransform(3.0f * DeltaTime, 0.0f);
	const FTransform Target = MakeMovingTransform(3.0f * DeltaTime, 1.0f);
	const FValueSpace MeshRotationSpace(EMixedSpaceFlags::MeshRotation);

	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, Source, MeshRotationSpace), MakeInput(Fixture, Target, MeshRotationSpace));
	const FPoseValueBundleCoWRef CrossFadeRef = Fixture.Blend(CrossFadeOp, MakeInput(Fixture, Source, MeshRotationSpace), MakeInput(Fixture, Target, MeshRotationSpace));
	CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(GetBoneTransform(CrossFadeRef.Get(), SpineBoneName), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.CurvesAndAttributesAreCrossFaded", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(GlobalWeightB);

	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(0.0f)), FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(1.0f)));
	CHECK(GetCurveWeightB(OutputRef.Get(), CurveWithEntryName) == ApproxWeight(GlobalWeightB));
	CHECK(GetTransformAttributeWeightB(OutputRef.Get(), TransformWithEntryName) == ApproxWeight(GlobalWeightB));
	CHECK(GetVectorAttributeWeightB(OutputRef.Get(), VectorWithEntryName) == ApproxWeight(GlobalWeightB));
	CHECK(GetUnboundVectorWeightB(OutputRef.Get(), UnboundVectorName) == ApproxWeight(GlobalWeightB));
}

TEST_CASE("CrossInertialBlendOps.EmptyInputsBlendWithTheConvertedReferencePose", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());

	// The bones have a reference rotation, so the converted reference pose differs from identities.
	FPerValueEvaluatorFixture Fixture({}, FQuat(FVector(1.0, 0.0, 0.0), 0.5));

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(GlobalWeightB);
	FUAFBlendTwoAnimOp CrossFadeOp;
	SetupCrossFadeOp(CrossFadeOp, GlobalWeightB);

	// A mesh rotation input makes the empty input take the reference pose in mesh rotation space.
	const FTransform Transform = MakeMovingTransform(0.0f, 1.0f);
	const FValueSpace MeshRotationSpace(EMixedSpaceFlags::MeshRotation);

	bool bEmptySource = true;
	SECTION("Empty source")
	{
	}

	SECTION("Empty target")
	{
		bEmptySource = false;
	}

	const FPoseValueBundleCoWRef OutputRef = bEmptySource
		? Fixture.Blend(Op, MakeEmptyInput(Fixture), MakeInput(Fixture, Transform, MeshRotationSpace))
		: Fixture.Blend(Op, MakeInput(Fixture, Transform, MeshRotationSpace), MakeEmptyInput(Fixture));
	const FPoseValueBundleCoWRef CrossFadeRef = bEmptySource
		? Fixture.Blend(CrossFadeOp, MakeEmptyInput(Fixture), MakeInput(Fixture, Transform, MeshRotationSpace))
		: Fixture.Blend(CrossFadeOp, MakeInput(Fixture, Transform, MeshRotationSpace), MakeEmptyInput(Fixture));

	// An identity pose in place of the reference pose blends to another rotation.
	const FPoseValueBundleCoWRef IdentityRef = bEmptySource
		? Fixture.Blend(CrossFadeOp, MakeInput(Fixture, FTransform::Identity, MeshRotationSpace), MakeInput(Fixture, Transform, MeshRotationSpace))
		: Fixture.Blend(CrossFadeOp, MakeInput(Fixture, Transform, MeshRotationSpace), MakeInput(Fixture, FTransform::Identity, MeshRotationSpace));

	const FTransform Output = GetBoneTransform(OutputRef.Get(), SpineBoneName);
	CHECK(OutputRef.Get().GetValueSpace() == CrossFadeRef.Get().GetValueSpace());
	CHECK(Output.Equals(GetBoneTransform(CrossFadeRef.Get(), SpineBoneName), 1.e-3));
	CHECK_FALSE(Output.Equals(GetBoneTransform(IdentityRef.Get(), SpineBoneName), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.BothInputsEmptyGivesAnEmptyPose", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(GlobalWeightB);

	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeEmptyInput(Fixture), MakeEmptyInput(Fixture));
	CHECK(OutputRef.Get().IsEmpty());
}

TEST_CASE("CrossInertialBlendOps.AdditiveAndNonAdditiveInputsGiveAnEmptyPose", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(GlobalWeightB);

	// The filter passes the additive source through, and the cross fade never blends an additive input with a non-additive one.
	FLogScopedVerbosityOverride LogOverride(&LogAnimation, ELogVerbosity::Fatal);
	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, FTransform::Identity, FValueSpace(EValueSpaceType::Local, true)), MakeInput(Fixture, FTransform::Identity, FValueSpace(EValueSpaceType::Local)));
	CHECK(OutputRef.Get().IsEmpty());
}

TEST_CASE("CrossInertialBlendOps.MeshRotationTargetMatchesCrossFade", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	Op.SetTargetWeight(GlobalWeightB);
	FUAFBlendTwoAnimOp CrossFadeOp;
	SetupCrossFadeOp(CrossFadeOp, GlobalWeightB);

	// The source is local and the target is in mesh rotation space, so both ops blend in mesh rotation space and return local.
	const FTransform Source = MakeMovingTransform(0.0f, 0.0f);
	const FTransform Target = MakeMovingTransform(0.0f, 1.0f);
	const FValueSpace LocalSpace(EValueSpaceType::Local);
	const FValueSpace MeshRotationSpace(EMixedSpaceFlags::MeshRotation);

	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, Source, LocalSpace), MakeInput(Fixture, Target, MeshRotationSpace));
	const FPoseValueBundleCoWRef CrossFadeRef = Fixture.Blend(CrossFadeOp, MakeInput(Fixture, Source, LocalSpace), MakeInput(Fixture, Target, MeshRotationSpace));

	CHECK(OutputRef.Get().GetValueSpace() == FValueSpace(EValueSpaceType::Local));
	CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(GetBoneTransform(CrossFadeRef.Get(), SpineBoneName), 1.e-3));
}

TEST_CASE("CrossInertialBlendOps.AdditiveInputsAreCrossFaded", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// Additive bones are cross faded, so even a slow filter matches the cross fade on moving inputs.
	FCrossInertialBlendOps Op;
	SetupOp(Op, LongSmoothingTime);
	const FValueSpace AdditiveSpace(EValueSpaceType::Local, true);

	for (int32 Step = 0; Step < 5; ++Step)
	{
		const float Time = Step * DeltaTime;
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		Op.SetTargetWeight(GlobalWeightB);

		const FTransform Source = MakeMovingTransform(Time, 0.0f);
		const FTransform Target = MakeMovingTransform(Time, 1.0f);

		FUAFBlendTwoAnimOp CrossFadeOp;
		SetupCrossFadeOp(CrossFadeOp, GlobalWeightB);

		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, Source, AdditiveSpace), MakeInput(Fixture, Target, AdditiveSpace));
		const FPoseValueBundleCoWRef CrossFadeRef = Fixture.Blend(CrossFadeOp, MakeInput(Fixture, Source, AdditiveSpace), MakeInput(Fixture, Target, AdditiveSpace));
		CHECK(OutputRef.Get().GetValueSpace() == AdditiveSpace);
		CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(GetBoneTransform(CrossFadeRef.Get(), SpineBoneName), 1.e-3));
	}
}

TEST_CASE("CrossInertialBlendOps.NetSerializeRestoresTheSettingsAndRestartsTheSprings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	constexpr float SmoothingTime = 0.2f;
	FCrossInertialBlendOps Op;
	SetupOp(Op, SmoothingTime, HalfSecondBlendTime);
	Op.SetTargetWeight(0.3f);
	RunMovingBlend(Fixture, Op, 3);
	Op.Advance(DeltaTime);

	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Op.NetSerialize(Writer);

	FCrossInertialBlendOps RestoredOp;
	FMemoryReader Reader(Bytes);
	RestoredOp.NetSerialize(Reader);

	// The node sets the cross fade weight on every update, so the snapshot holds only the filter.
	RestoredOp.SetTargetWeight(0.3f);

	// A fresh op with the same settings and elapsed time starts its springs on the same frame.
	FCrossInertialBlendOps ReferenceOp;
	SetupOp(ReferenceOp, SmoothingTime, HalfSecondBlendTime);
	ReferenceOp.SetTargetWeight(0.3f);
	ReferenceOp.Advance(3.0f * DeltaTime);

	for (int32 Step = 3; Step < 7; ++Step)
	{
		if (Step > 3)
		{
			RestoredOp.Advance(DeltaTime);
			ReferenceOp.Advance(DeltaTime);
		}
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FTransform Target = MakeMovingTransform(Step * DeltaTime, 1.0f);
		const FTransform RestoredOutput = BlendSpine(Fixture, RestoredOp, Source, Target);
		CHECK(RestoredOutput.Equals(BlendSpine(Fixture, ReferenceOp, Source, Target), 1.e-5));
		if (Step == 3)
		{
			CHECK(RestoredOutput.Equals(CrossFadeSpine(Fixture, Source, Target, 0.3f), 1.e-3));
		}
		else
		{
			CHECK_FALSE(RestoredOutput.Equals(CrossFadeSpine(Fixture, Source, Target, 0.3f), 1.e-3));
		}
	}
}

TEST_CASE("FUAFCrossInertialBlendTransitionDesc.ZeroDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FUAFAnimNodeReferenceCollector GCReferences;
	FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);

	FUAFCrossInertialBlendTransitionDesc Desc;
	Desc.Duration = 0.0f;
	CHECK(Desc.GetDuration(Context) == 0.0f);

	const FUAFAnimNodePtr Target = MakeAnimNode<FUAFNullPoseNode>(Context);
	FUAFAnimNodePtr Transition = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), Target);
	CHECK(Transition == Target);
}

TEST_CASE("FUAFCrossInertialBlendTransitionDesc.CreatesANodeThatDrivesTheOp", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFAnimNodeReferenceCollector GCReferences;

	// The node's op matches a reference op built from the desc's settings and driven by the same update times.
	constexpr float Duration = 0.5f;
	constexpr float SmoothingTimeScale = 2.0f;
	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		FUAFCrossInertialBlendTransitionDesc Desc;
		Desc.Duration = Duration;
		Desc.BlendOption = EAlphaBlendOption::Linear;
		Desc.SmoothingTimeScale = SmoothingTimeScale;
		Transition = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context));
	}
	REQUIRE(Transition->GetTypeId() == FCrossInertialBlendTransitionNode::AnimNodeTypeId);

	FCrossInertialBlendOps ReferenceOp;
	SetupOp(ReferenceOp, SmoothingTimeScale * FCrossInertialBlendTransitionNode::SmoothingTimePerDuration * Duration, Duration);

	for (int32 Step = 0; Step < 6; ++Step)
	{
		const float StepDeltaTime = Step > 0 ? DeltaTime : 0.0f;
		{
			FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, StepDeltaTime);
			UpdateGraph(Context, *Transition);
		}
		ReferenceOp.Advance(StepDeltaTime);
		ReferenceOp.SetTargetWeight(Step * DeltaTime / Duration);

		REQUIRE(Transition->GetPostAnimOp() != nullptr);
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FTransform Target = MakeMovingTransform(Step * DeltaTime, 1.0f);
		const FTransform Output = BlendSpine(Fixture, *Transition->GetPostAnimOp(), Source, Target);
		CHECK(Output.Equals(BlendSpine(Fixture, ReferenceOp, Source, Target), 1.e-4));
		if (Step > 1)
		{
			CHECK_FALSE(Output.Equals(CrossFadeSpine(Fixture, Source, Target, Step * DeltaTime / Duration), 1.e-3));
		}
	}
}

TEST_CASE("FCrossInertialBlendTransitionNode.UsesBlendOption", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFAnimNodeReferenceCollector GCReferences;

	EAlphaBlendOption BlendOption = EAlphaBlendOption::Linear;
	SECTION("Linear")
	{
	}

	SECTION("Hermite cubic")
	{
		BlendOption = EAlphaBlendOption::HermiteCubic;
	}

	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = MakeAnimNode<FCrossInertialBlendTransitionNode>(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context),
			TransitionDuration, BlendOption, EUAFTimedTransitionPhaseSync::None, ZeroSmoothingTimeScale);
	}

	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.25f);
		UpdateGraph(Context, *Transition);
	}

	// A zero smoothing time is a cross fade, so the bones take the target weight after the blend option.
	REQUIRE(Transition->GetPostAnimOp() != nullptr);
	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(*Transition->GetPostAnimOp(), FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(0.0f)), FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(1.0f)));
	CHECK(GetBoneWeightB(OutputRef.Get(), SpineBoneName) == ApproxWeight(FAlphaBlend::AlphaToBlendOption(0.25f, BlendOption)));
}

TEST_CASE("FCrossInertialBlendTransitionNode.CompletingLeavesNoOps", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FUAFAnimNodeReferenceCollector GCReferences;
	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = MakeAnimNode<FCrossInertialBlendTransitionNode>(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context),
			ShortDuration, EAlphaBlendOption::Linear);
	}

	// The node has no interface id of its own to Cast with.
	REQUIRE(Transition->GetTypeId() == FCrossInertialBlendTransitionNode::AnimNodeTypeId);
	const FCrossInertialBlendTransitionNode* CrossInertialTransition = static_cast<const FCrossInertialBlendTransitionNode*>(Transition.GetReference());

	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.033f);
		UpdateGraph(Context, *Transition);
	}
	CHECK_FALSE(CrossInertialTransition->IsComplete());
	CHECK(CrossInertialTransition->GetPostAnimOp() != nullptr);

	// The source is gone once the transition completes, so an op that pops it would unbalance the stack.
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.033f);
		UpdateGraph(Context, *Transition);
	}
	CHECK(CrossInertialTransition->IsComplete());
	CHECK_FALSE(CrossInertialTransition->GetSource().IsValid());
	CHECK(CrossInertialTransition->GetPostAnimOp() == nullptr);
}

TEST_CASE("FCrossInertialBlendTransitionNode.CloneMidBlendKeepsTheBlendAndRestartsTheSprings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	TArray<TInstancedStruct<FUAFAnimNodeDesc>> RestoredDescs;
	FUAFAnimNodeReferenceCollector GCReferences;

	const UAnimSequence* NoSequence = nullptr;
	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = MakeAnimNode<FCrossInertialBlendTransitionNode>(Context, MakeAnimNode<FUAFSequencePlayerNode>(Context, NoSequence), MakeAnimNode<FUAFSequencePlayerNode>(Context, NoSequence),
			TransitionDuration, EAlphaBlendOption::Linear, EUAFTimedTransitionPhaseSync::None, DefaultSmoothingTimeScale);
	}

	for (int32 Step = 0; Step < 4; ++Step)
	{
		{
			FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, Step > 0 ? DeltaTime : 0.0f);
			UpdateGraph(Context, *Transition);
		}
		REQUIRE(Transition->GetPostAnimOp() != nullptr);
		const FTransform Discarded = BlendSpine(Fixture, *Transition->GetPostAnimOp(), MakeMovingTransform(Step * DeltaTime, 0.0f), MakeMovingTransform(Step * DeltaTime, 1.0f));
	}

	TArray<uint8> Buffer = SaveToBuffer(*Transition);
	FUAFAnimNodePtr Clone;
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Clone = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		FUAFNetArchive Reader(Buffer, false);
		Clone = CloneAnimNodeTree(Reader, Context, RestoredDescs);
	}

	REQUIRE(Clone.IsValid());
	REQUIRE(Clone->GetTypeId() == FCrossInertialBlendTransitionNode::AnimNodeTypeId);
	REQUIRE(Clone->GetPostAnimOp() != nullptr);
	CHECK(Clone->GetPostAnimOp() != Transition->GetPostAnimOp());

	// The clone keeps the target weight, and its springs restart from the current difference.
	const float TargetWeight = 3.0f * DeltaTime;
	const FTransform Source = MakeMovingTransform(4.0f * DeltaTime, 0.0f);
	const FTransform Target = MakeMovingTransform(4.0f * DeltaTime, 1.0f);
	const FTransform CrossFade = CrossFadeSpine(Fixture, Source, Target, TargetWeight);
	CHECK(BlendSpine(Fixture, *Clone->GetPostAnimOp(), Source, Target).Equals(CrossFade, 1.e-3));
	CHECK_FALSE(BlendSpine(Fixture, *Transition->GetPostAnimOp(), Source, Target).Equals(CrossFade, 1.e-3));

	// The clone keeps the filter settings, so it matches a fresh filter with the same settings and elapsed time.
	FCrossInertialBlendOps ReferenceOp;
	SetupOp(ReferenceOp, DefaultSmoothingTimeScale * FCrossInertialBlendTransitionNode::SmoothingTimePerDuration * TransitionDuration, TransitionDuration);
	ReferenceOp.Advance(3.0f * DeltaTime);
	ReferenceOp.SetTargetWeight(TargetWeight);
	const FTransform ReferenceDiscarded = BlendSpine(Fixture, ReferenceOp, Source, Target);

	for (int32 Step = 5; Step < 8; ++Step)
	{
		{
			FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, DeltaTime);
			UpdateGraph(Context, *Clone);
		}
		ReferenceOp.Advance(DeltaTime);
		const float StepTargetWeight = (Step - 1) * DeltaTime / TransitionDuration;
		ReferenceOp.SetTargetWeight(StepTargetWeight);

		REQUIRE(Clone->GetPostAnimOp() != nullptr);
		const FTransform StepSource = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FTransform StepTarget = MakeMovingTransform(Step * DeltaTime, 1.0f);
		const FTransform Output = BlendSpine(Fixture, *Clone->GetPostAnimOp(), StepSource, StepTarget);
		CHECK(Output.Equals(BlendSpine(Fixture, ReferenceOp, StepSource, StepTarget), 1.e-4));
		if (Step > 5)
		{
			CHECK_FALSE(Output.Equals(CrossFadeSpine(Fixture, StepSource, StepTarget, StepTargetWeight), 1.e-3));
		}
	}
}

TEST_CASE("FCrossInertialBlendTransitionNode.CloneAfterCompletionHasNoOp", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	TArray<TInstancedStruct<FUAFAnimNodeDesc>> RestoredDescs;
	FUAFAnimNodeReferenceCollector GCReferences;

	const UAnimSequence* NoSequence = nullptr;
	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = MakeAnimNode<FCrossInertialBlendTransitionNode>(Context, MakeAnimNode<FUAFSequencePlayerNode>(Context, NoSequence), MakeAnimNode<FUAFSequencePlayerNode>(Context, NoSequence),
			ShortDuration, EAlphaBlendOption::Linear);
	}

	for (int32 Step = 0; Step < 2; ++Step)
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.033f);
		UpdateGraph(Context, *Transition);
	}
	REQUIRE(Transition->GetPostAnimOp() == nullptr);

	TArray<uint8> Buffer = SaveToBuffer(*Transition);
	FUAFAnimNodePtr Clone;
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Clone = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		FUAFNetArchive Reader(Buffer, false);
		Clone = CloneAnimNodeTree(Reader, Context, RestoredDescs);
	}

	REQUIRE(Clone.IsValid());
	CHECK(Clone->GetPostAnimOp() == nullptr);
}

TEST_CASE("CrossInertialBlendOps.NonCommutingRotationsMatchCrossFadeWhenStatic", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// Rotations about different axes do not commute, so a difference taken on the wrong side of the target shows up.
	// Still inputs keep the springs at rest, so the output stays on the cross fade.
	const FTransform Source(FQuat(FVector(1.0, 0.0, 0.0), 1.1), FVector(3.0, 0.0, 0.0));
	const FTransform Target(FQuat(FVector(0.0, 0.0, 1.0), 0.7), FVector(0.0, 4.0, 0.0));
	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	for (int32 Step = 0; Step < 5; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const float TargetWeight = 0.15f * Step;
		Op.SetTargetWeight(TargetWeight);
		CHECK(BlendSpine(Fixture, Op, Source, Target).Equals(CrossFadeSpine(Fixture, Source, Target, TargetWeight), 1.e-4));
	}
}

TEST_CASE("CrossInertialBlendOps.NonUniformScaleMatchesCrossFadeWhenStatic", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// Each axis of the scale has its own difference, so a bone transform type with per-axis scale keeps them apart.
	const FVector SourceScale(1.0, 2.0, 3.0);
	const FVector TargetScale(2.0, 1.0, 0.5);
	const FTransform Source(FQuat::Identity, FVector::ZeroVector, SourceScale);
	const FTransform Target(FQuat::Identity, FVector::ZeroVector, TargetScale);
	FCrossInertialBlendOps Op;
	SetupOp(Op, DefaultSmoothingTime);
	for (int32 Step = 0; Step < 5; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const float TargetWeight = 0.15f * Step;
		Op.SetTargetWeight(TargetWeight);
		const FVector Scale = BlendSpine(Fixture, Op, Source, Target, EBoneTransformType::VQVd).GetScale3D();
		CHECK(Scale.Equals(FMath::Lerp(SourceScale, TargetScale, double(TargetWeight)), 1.e-4));
	}
}

namespace UE::UAF::Tests::CrossInertialBlend
{
	const FName BlendTimeName = TEXT("BlendTime");
	const FName SmoothingTimeScaleName = TEXT("SmoothingTimeScale");

	// Binds the Duration and the SmoothingTimeScale of InDesc to float variables of the host of InGraph.
	// The variables hold InDuration and InSmoothingTimeScale.
	void BindSettings(AssetParameterOverrideTests::FOverrideTestGraph& InGraph, FUAFCrossInertialBlendTransitionDesc& InDesc, float InDuration, float InSmoothingTimeScale)
	{
		UUAFSharedVariables* HostAsset = InGraph.MakeHost(
			{
				{ BlendTimeName, EPropertyBagPropertyType::Float, EUAFVariableScope::Internal },
				{ SmoothingTimeScaleName, EPropertyBagPropertyType::Float, EUAFVariableScope::Internal },
			});
		AssetParameterOverrideTests::FFixture::GetVariableDefaults(*HostAsset).SetValueFloat(BlendTimeName, InDuration);
		AssetParameterOverrideTests::FFixture::GetVariableDefaults(*HostAsset).SetValueFloat(SmoothingTimeScaleName, InSmoothingTimeScale);
		InGraph.Host.InitializeFromAsset(HostAsset, nullptr);
		InDesc.Duration.SetBinding(AssetParameterOverrideTests::MakeVariableBinding(HostAsset, BlendTimeName));
		InDesc.SmoothingTimeScale.SetBinding(AssetParameterOverrideTests::MakeVariableBinding(HostAsset, SmoothingTimeScaleName));
	}

	// Updates the transition at the root of InGraph for a few frames.
	// Each frame, the output of the transition's op has to match the output of InReferenceOp, which gets the same updates.
	void CheckTransitionMatchesReferenceOp(FPerValueEvaluatorFixture& Fixture, AssetParameterOverrideTests::FOverrideTestGraph& InGraph, FCrossInertialBlendOps& InReferenceOp,
		float InDuration)
	{
		for (int32 Step = 0; Step < 6; ++Step)
		{
			const float StepDeltaTime = Step > 0 ? DeltaTime : 0.0f;
			{
				FUAFAnimGraphUpdateContext Context(nullptr, &InGraph.Host, InGraph.GCReferences, StepDeltaTime);
				UpdateGraph(Context, *InGraph.Root);
			}
			InReferenceOp.Advance(StepDeltaTime);
			InReferenceOp.SetTargetWeight(Step * DeltaTime / InDuration);

			REQUIRE(InGraph.Root->GetPostAnimOp() != nullptr);
			const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
			const FTransform Target = MakeMovingTransform(Step * DeltaTime, 1.0f);
			CHECK(BlendSpine(Fixture, *InGraph.Root->GetPostAnimOp(), Source, Target).Equals(BlendSpine(Fixture, InReferenceOp, Source, Target), 1.e-4));
		}
	}
}

TEST_CASE("FUAFCrossInertialBlendTransitionDesc.BoundSettingsAreUsed", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF::Tests;

	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// The bound values differ from the constants, so a desc that reads the constants makes another blend.
	constexpr float BoundDuration = 0.5f;
	constexpr float BoundSmoothingTimeScale = 2.0f;
	AssetParameterOverrideTests::FOverrideTestGraph Graph;
	FUAFCrossInertialBlendTransitionDesc Desc;
	Desc.BlendOption = EAlphaBlendOption::Linear;
	REQUIRE(Desc.Duration.GetConstantValue() != BoundDuration);
	REQUIRE(Desc.SmoothingTimeScale.GetConstantValue() != BoundSmoothingTimeScale);
	BindSettings(Graph, Desc, BoundDuration, BoundSmoothingTimeScale);
	{
		FUAFAnimGraphUpdateContext Context(nullptr, &Graph.Host, Graph.GCReferences, 0.0f);
		CHECK(Desc.GetDuration(Context) == BoundDuration);
		Graph.Root = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context));
	}
	REQUIRE(Graph.Root->GetTypeId() == FCrossInertialBlendTransitionNode::AnimNodeTypeId);

	FCrossInertialBlendOps ReferenceOp;
	SetupOp(ReferenceOp, BoundSmoothingTimeScale * FCrossInertialBlendTransitionNode::SmoothingTimePerDuration * BoundDuration, BoundDuration);
	CheckTransitionMatchesReferenceOp(Fixture, Graph, ReferenceOp, BoundDuration);
}

TEST_CASE("FUAFCrossInertialBlendTransitionDesc.BoundNegativeSmoothingTimeScaleGivesACrossFade", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF::Tests;

	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	constexpr float BoundDuration = 0.5f;
	AssetParameterOverrideTests::FOverrideTestGraph Graph;
	FUAFCrossInertialBlendTransitionDesc Desc;
	Desc.BlendOption = EAlphaBlendOption::Linear;
	BindSettings(Graph, Desc, BoundDuration, -1.0f);
	{
		FUAFAnimGraphUpdateContext Context(nullptr, &Graph.Host, Graph.GCReferences, 0.0f);
		Graph.Root = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context));
	}
	REQUIRE(Graph.Root->GetTypeId() == FCrossInertialBlendTransitionNode::AnimNodeTypeId);

	FCrossInertialBlendOps ReferenceOp;
	SetupOp(ReferenceOp, ZeroSmoothingTime, BoundDuration);
	CheckTransitionMatchesReferenceOp(Fixture, Graph, ReferenceOp, BoundDuration);
}

TEST_CASE("FUAFCrossInertialBlendTransitionDesc.BoundNegativeDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF::Tests;

	AssetParameterOverrideTests::FOverrideTestGraph Graph;
	FUAFCrossInertialBlendTransitionDesc Desc;
	BindSettings(Graph, Desc, -1.0f, 1.0f);

	FUAFAnimGraphUpdateContext Context(nullptr, &Graph.Host, Graph.GCReferences, 0.0f);
	CHECK(Desc.GetDuration(Context) == -1.0f);
	const FUAFAnimNodePtr Target = MakeAnimNode<FUAFNullPoseNode>(Context);
	FUAFAnimNodePtr Transition = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), Target);
	CHECK(Transition == Target);
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.EmptyTargetPushesTheSource", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	const FTransform Source = MakeMovingTransform(0.0f, 0.0f);
	const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, Source, FValueSpace(EValueSpaceType::Local)), MakeEmptyInput(Fixture));
	CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(Source, 1.e-6));
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.UnfilterableInputsPushTheSourceOverSeveralFrames", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	FValueSpace SourceSpace(EValueSpaceType::Local);
	FValueSpace TargetSpace(EValueSpaceType::Local);
	SECTION("Additive source")
	{
		SourceSpace = FValueSpace(EValueSpaceType::Local, true);
		TargetSpace = SourceSpace;
	}

	SECTION("Mesh rotation target")
	{
		TargetSpace = FValueSpace(EMixedSpaceFlags::MeshRotation);
	}

	SECTION("Zero smoothing time")
	{
		Op.SetSmoothingTime(ZeroSmoothingTime);
	}

	// Moving inputs would pull a running spring away from the source after the first frame.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MakeInput(Fixture, Source, SourceSpace), MakeInput(Fixture, MakeMovingTransform(Step * DeltaTime, 1.0f), TargetSpace));
		CHECK(OutputRef.Get().GetValueSpace() == SourceSpace);
		CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(Source, 1.e-5));
	}
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.MismatchedBoneTransformTypesPushTheSource", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, FPoseValueBundleCoWRef::MakeFrom(MakePose(Fixture, Source, EBoneTransformType::VQSf)),
			FPoseValueBundleCoWRef::MakeFrom(MakePose(Fixture, MakeMovingTransform(Step * DeltaTime, 1.0f), EBoneTransformType::VQVd)));
		CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(Source, 1.e-5));
	}
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.SourceCurvesAndAttributesPassThrough", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	// Input A is all zeroes and input B is all ones, so a weight of zero means the source values.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(0.0f)), FPoseValueBundleCoWRef::MakeFrom(Fixture.MakePose(1.0f)));
		CHECK(GetCurveWeightB(OutputRef.Get(), CurveWithEntryName) == ApproxWeight(0.0f));
		CHECK(GetTransformAttributeWeightB(OutputRef.Get(), TransformWithEntryName) == ApproxWeight(0.0f));
		CHECK(GetVectorAttributeWeightB(OutputRef.Get(), VectorWithEntryName) == ApproxWeight(0.0f));
		CHECK(GetUnboundVectorWeightB(OutputRef.Get(), UnboundVectorName) == ApproxWeight(0.0f));
	}
}

TEST_CASE("FCrossInertialBlendTransitionNode.MissingSourceInstallsNoOps", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FUAFAnimNodeReferenceCollector GCReferences;

	FUAFAnimNodePtr Transition;
	// A failed REQUIRE unwinds past the end of the test, so the node is released inside an update context either way.
	ON_SCOPE_EXIT
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = nullptr;
	};
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, 0.0f);
		Transition = MakeAnimNode<FCrossInertialBlendTransitionNode>(Context, FUAFAnimNodePtr(), MakeAnimNode<FUAFNullPoseNode>(Context), TransitionDuration, EAlphaBlendOption::Linear);
	}

	// The ops pop a source and a target, so a node with one child must install none.
	CHECK(Transition->GetPostAnimOp() == nullptr);
	{
		FUAFAnimGraphUpdateContext Context(nullptr, nullptr, GCReferences, DeltaTime);
		UpdateGraph(Context, *Transition);
	}
	CHECK(Transition->GetPostAnimOp() == nullptr);
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.MismatchedNamedSetsPushTheSource", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	const FName UpperBodySetName(TEXT("UpperBody"));
	const FSetDesc Sets[] = { { UpperBodySetName, NAME_None, { SpineBoneName, HeadBoneName } } };
	FPerValueEvaluatorFixture Fixture(Sets);
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	// The source holds only the upper body set, so its set indices don't match the target's.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		FPoseValueBundleCoWRef TargetRef = MakeInput(Fixture, MakeMovingTransform(Step * DeltaTime, 1.0f), FValueSpace(EValueSpaceType::Local));
		REQUIRE(Fixture.Evaluator->PushEvaluationContext(UpperBodySetName));
		FPoseValueBundleCoWRef SourceRef = MakeInput(Fixture, Source, FValueSpace(EValueSpaceType::Local));
		REQUIRE(Fixture.Evaluator->PopEvaluationContext());

		const FPoseValueBundleCoWRef OutputRef = Fixture.Blend(Op, MoveTemp(SourceRef), MoveTemp(TargetRef));
		CHECK(GetBoneTransform(OutputRef.Get(), SpineBoneName).Equals(Source, 1.e-5));
	}
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.ZeroBlendTimeKeepsTheOutputFinite", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(0.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	// The velocity damping divides by the blend time, so a blend time of zero must not turn the springs into NaN.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Output = BlendSpine(Fixture, Op, MakeMovingTransform(Step * DeltaTime, 0.0f), MakeMovingTransform(Step * DeltaTime, 1.0f));
		CHECK_FALSE(Output.ContainsNaN());
	}
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.NegativeAdvanceIsIgnored", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;
	FUAFCrossInertialFilterAnimOp Op;
	FUAFCrossInertialFilterAnimOp ReferenceOp;
	for (FUAFCrossInertialFilterAnimOp* EachOp : { &Op, &ReferenceOp })
	{
		EachOp->SetBlendTime(1.0f);
		EachOp->SetSmoothingTime(DefaultSmoothingTime);
	}

	// A negative step would run the springs backwards, so the op treats it as no time passing.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(-DeltaTime);
			Op.Advance(DeltaTime);
			ReferenceOp.Advance(DeltaTime);
		}
		const FTransform Source = MakeMovingTransform(Step * DeltaTime, 0.0f);
		const FTransform Target = MakeMovingTransform(Step * DeltaTime, 1.0f);
		CHECK(BlendSpine(Fixture, Op, Source, Target).Equals(BlendSpine(Fixture, ReferenceOp, Source, Target), 1.e-6));
	}
}

TEST_CASE("FCrossInertialBlendTransitionNode.SmoothingTimePerDurationMatchesItsDerivation", "[UAF][UAFAnimNode][unit][MustPass]")
{
	// The -3 dB cut off of a critically damped spring is a period of half the duration at this smoothing time.
	CHECK(FCrossInertialBlendTransitionNode::SmoothingTimePerDuration == Catch::Approx(FMath::Sqrt(FMath::Sqrt(2.0) - 1.0) / UE_DOUBLE_TWO_PI).epsilon(1.e-3));
}

TEST_CASE("FUAFCrossInertialFilterAnimOp.FilteredSourceStaysContinuousWhenTheAxisSwingsNearAFullTurn", "[UAF][UAFAnimNode][unit][MustPass]")
{
	FMemMark MemMark(FMemStack::Get());
	FPerValueEvaluatorFixture Fixture;

	// The target turns almost a full turn about Z against a still source, then settles on a small tilt about X.
	// The difference is then close to the identity, but its shortest arc swings from Z to X.
	// The filtered source keeps turning the short way to the target, and an offset that unwound a turn would swing much further.
	constexpr double TurnStep = 0.3;
	constexpr int32 NumTurnSteps = 21;
	FUAFCrossInertialFilterAnimOp Op;
	Op.SetBlendTime(1.0f);
	Op.SetSmoothingTime(DefaultSmoothingTime);

	FQuat PreviousRotation = FQuat::Identity;
	double TravelAfterSwing = 0.0;
	for (int32 Step = 0; Step < NumTurnSteps + 15; ++Step)
	{
		if (Step > 0)
		{
			Op.Advance(DeltaTime);
		}
		const FTransform Target(Step < NumTurnSteps ? FQuat(FVector(0.0, 0.0, 1.0), TurnStep * Step) : FQuat(FVector(1.0, 0.0, 0.0), 0.05));
		const FQuat Rotation = BlendSpine(Fixture, Op, FTransform::Identity, Target).GetRotation();
		if (Step > 0)
		{
			CHECK(Rotation.AngularDistance(PreviousRotation) < 1.5 * TurnStep);
		}
		if (Step >= NumTurnSteps)
		{
			TravelAfterSwing += Rotation.AngularDistance(PreviousRotation);
		}
		PreviousRotation = Rotation;
	}
	CHECK(TravelAfterSwing < 2.0);
}
