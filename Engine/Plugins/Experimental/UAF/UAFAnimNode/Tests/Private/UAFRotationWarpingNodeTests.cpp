// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "Math/SpringMath.h"
#include "Misc/MemStack.h"
#include "UAF/AbstractSkeleton/AbstractSkeletonLabelCollection.h"
#include "UAF/AnimNodeCore/UAFModifierAnimNode.h"
#include "UAF/AnimNodes/UAFRotationWarpingNode.h"
#include "UAF/AnimOps/UAFNullAnimOp.h"
#include "UAF/AnimOps/UAFRotationWarpingAnimOp.h"
#include "UAF/AnimOps/UAFWarpingAnimOpUtils.h"
#include "UAFWarpingClipTestFixtures.h"
#include "UAFWarpingTestFixtures.h"
#include "UObject/StrongObjectPtr.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace UE::UAF::RotationWarpingTests
{
using WarpingClipTests::FTestClip;
using WarpingClipTests::SetPredictedYaw;
using WarpingTests::DeltaTime;

static const FName AlphaAttributeName("RotationWarpingAlpha");

// This update's root motion: 300 cm/s forward, turning 10 degrees.
static const FTransform IncomingRootMotion(FQuat(FVector::UpVector, FMath::DegreesToRadians(10.0f)), FVector(10.0, 0.0, 0.0));

// A gate no speed passes, to switch scaling or the spring off.
static constexpr float UnreachableSpeed = 1.e6f;

struct FRotationEvaluatorFixture : WarpingTests::FRootMotionPoseFixture
{
	bool Setup()
	{
		FloatAttributeNames.Add(AlphaAttributeName);
		return FRootMotionPoseFixture::Setup();
	}

	// Evaluates the AnimOp over IncomingRootMotion, with the alpha attribute at InAlphaAttribute, and returns the yaw it leaves.
	float EvaluateYaw(FUAFRotationWarpingAnimOp& AnimOp, float InAlphaAttribute = 1.0f)
	{
		const WarpingTests::FEvaluatedPose Result = Evaluate(AnimOp, IncomingRootMotion, [InAlphaAttribute](FRootMotionPoseFixture& Fixture)
		{
			Fixture.SetFloatAttribute(AlphaAttributeName, InAlphaAttribute);
		});
		return FRotator(Result.RootMotion.GetRotation()).Yaw;
	}
};

static void Configure(FUAFRotationWarpingAnimOp& AnimOp, const FTestClip* Clip, float InTargetYaw)
{
	AnimOp.DeltaTime = DeltaTime;
	AnimOp.Alpha = 1.0f;
	AnimOp.RootBoneTransform = FTransform::Identity;
	AnimOp.TargetOrientation = FQuat(FVector::UpVector, FMath::DegreesToRadians(InTargetYaw));
	AnimOp.RootMotionProvider = Clip;
	AnimOp.Timeline = Clip;
}

// Returns the yaw the spring adds on its first update toward InTargetYaw, starting at rest.
[[nodiscard]] static float FirstSpringStepYaw(float InTargetYaw, float InSmoothingTime)
{
	FQuat Correction = FQuat::Identity;
	FVector Velocity = FVector::ZeroVector;
	SpringMath::CriticalSpringDamperQuat(Correction, Velocity, FQuat(FVector::UpVector, FMath::DegreesToRadians(InTargetYaw)), InSmoothingTime, DeltaTime);
	return FRotator(Correction).Yaw;
}

// Owns a Rotation Warping node, with the desc it reads.
struct FRotationWarpingGraph : WarpingClipTests::TModifierNodeTestGraph<FUAFRotationWarpingNodeDesc, FRotationWarpingNode, FUAFRotationWarpingAnimOp>
{
	FRotationWarpingGraph()
	{
		// Keeps the fade deterministic rather than relying on the engine wide default.
		Desc.BlendSettings.BlendOption = EAlphaBlendOption::Linear;
	}

	// Leaves the child slot to the null pose node, which is what an unconnected pose pin gives.
	void BuildWithoutChild()
	{
		Graph.Build([this](FUAFAnimGraphUpdateContext& Context)
		{
			return MakeAnimNode<FRotationWarpingNode>(Context, Desc);
		});
	}
};
}

TEST_CASE("FUAFRotationWarpingAnimOp.AlphaZeroLeavesRootMotion", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.Alpha = 0.0f;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f, 1.e-3f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.CurveAttributeDrivesTheAlpha", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.bUseAlphaAttribute = true;
	AnimOp.AlphaAttributeName = AlphaAttributeName;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp, 0.0f), 10.0f, 1.e-3f));
	CHECK_FALSE(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp, 1.0f), 10.0f, 1.e-3f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.MissingCurveAttributeFadesOut", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// Not running at the Alpha default, which is full strength.
	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.bUseAlphaAttribute = true;
	AnimOp.AlphaAttributeName = "NoSuchAttribute";

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f, 1.e-3f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.UnnamedCurveAttributeFadesOut", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// An unset label on the node names no attribute.
	// Alpha carries the full weight the Curve input type reports, and the AnimOp must not run off it.
	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.bUseAlphaAttribute = true;
	AnimOp.AlphaAttributeName = NAME_None;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f, 1.e-3f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.AlphaDrivesTheWeightWithoutAttributeMode", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// The Float and Bool input types leave attribute mode off, so an attribute at 0 is ignored.
	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.AlphaAttributeName = AlphaAttributeName;

	CHECK_FALSE(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp, 0.0f), 10.0f, 1.e-3f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.ScalingTakesTheShortWayAcross180", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// The clip turns 170 degrees, and the target sits 20 degrees past that, across 180.
	FTestClip Clip;
	SetPredictedYaw(Clip, 170.0f);

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, &Clip, -170.0f);
	AnimOp.DisableSpringBelowSpeed = UnreachableSpeed;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f * 190.0f / 170.0f, 1.e-2f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.MinScaleRatioKeepsTheClipsDirection", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// The target lies the other way from the clip's turn, so the raw ratio is negative.
	FTestClip Clip;
	SetPredictedYaw(Clip, 40.0f);

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, &Clip, -40.0f);
	AnimOp.DisableSpringBelowSpeed = UnreachableSpeed;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f * AnimOp.MinScaleRatio, 1.e-2f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.TurnPredictionTimeZeroDisablesScaling", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	FTestClip Clip;
	SetPredictedYaw(Clip, 40.0f);

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, &Clip, 80.0f);
	AnimOp.TurnPredictionTime = 0.0f;
	AnimOp.DisableSpringBelowSpeed = UnreachableSpeed;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f, 1.e-3f));
	CHECK(Clip.RequestedStartTimes.IsEmpty());
}

TEST_CASE("FUAFRotationWarpingAnimOp.SpringUsesTheSmoothingTimeAsGiven", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// With no prediction and the root at identity, the spring's whole target is the target orientation.
	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	AnimOp.SpringSmoothingTime = 0.3f;

	FQuat ExpectedCorrection = FQuat::Identity;
	FVector ExpectedVelocity = FVector::ZeroVector;
	SpringMath::CriticalSpringDamperQuat(ExpectedCorrection, ExpectedVelocity, AnimOp.TargetOrientation, 0.3f, DeltaTime);
	const float ExpectedYaw = 10.0f + FRotator(ExpectedCorrection).Yaw;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), ExpectedYaw, 1.e-2f));
	CHECK(AnimOp.AngularVelocity.Equals(ExpectedVelocity, 1.e-4));

	// 0 snaps to the target.
	AnimOp.SpringSmoothingTime = 0.0f;
	AnimOp.AngularVelocity = FVector::ZeroVector;
	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 100.0f, 1.e-2f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.SpringRunsWithoutAPrediction", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);

	CHECK(Fixture.EvaluateYaw(AnimOp) > 10.0f + 1.e-2f);
	CHECK_FALSE(AnimOp.AngularVelocity.IsNearlyZero());
}

TEST_CASE("FUAFRotationWarpingAnimOp.SpringClosesOnlyTheErrorAfterThePredictedTurn", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// Scaling is off, and the clip's own turn already reaches the target, so the spring has nothing to add.
	FTestClip Clip;
	SetPredictedYaw(Clip, 30.0f);

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, &Clip, 30.0f);
	AnimOp.DisableScalingBelowSpeed = UnreachableSpeed;

	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), 10.0f, 1.e-2f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.TurnUnderTheScalingGateLeavesTheWholeErrorToTheSpring", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	// The clip turns 15 degrees, under the 20 degree gate, so it counts as not turning.
	// The spring aims for the whole 90 degrees, as Steering's did, rather than the 75 left after the clip's turn.
	FTestClip Clip;
	SetPredictedYaw(Clip, 15.0f);

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, &Clip, 90.0f);
	AnimOp.DisableScalingBelowTurn = 20.0f;

	const float ExpectedYaw = 10.0f + FirstSpringStepYaw(90.0f, AnimOp.SpringSmoothingTime);
	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), ExpectedYaw, 1.e-2f));

	// Over the gate, the same clip leaves the spring only the error after its turn.
	AnimOp.AngularVelocity = FVector::ZeroVector;
	AnimOp.DisableScalingBelowTurn = 10.0f;
	AnimOp.DisableScalingBelowSpeed = UnreachableSpeed;
	const float ExpectedYawOverTheGate = 10.0f + FirstSpringStepYaw(75.0f, AnimOp.SpringSmoothingTime);
	CHECK(FMath::IsNearlyEqual(Fixture.EvaluateYaw(AnimOp), ExpectedYawOverTheGate, 1.e-2f));
}

TEST_CASE("FUAFRotationWarpingAnimOp.PausedUpdateKeepsTheSpringVelocity", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FMemMark MemMark(FMemStack::Get());

	FRotationEvaluatorFixture Fixture;
	REQUIRE(Fixture.Setup());

	FUAFRotationWarpingAnimOp AnimOp;
	Configure(AnimOp, nullptr, 90.0f);
	static_cast<void>(Fixture.EvaluateYaw(AnimOp));
	const FVector Velocity = AnimOp.AngularVelocity;
	REQUIRE_FALSE(Velocity.IsNearlyZero());

	AnimOp.DeltaTime = 0.0f;
	static_cast<void>(Fixture.EvaluateYaw(AnimOp));
	CHECK(AnimOp.AngularVelocity.Equals(Velocity));

	// A running update where the spring is gated off clears it.
	AnimOp.DeltaTime = DeltaTime;
	AnimOp.DisableSpringBelowSpeed = UnreachableSpeed;
	static_cast<void>(Fixture.EvaluateYaw(AnimOp));
	CHECK(AnimOp.AngularVelocity.IsZero());
}

TEST_CASE("FRotationWarpingNode.NoChildStillRunsTheAnimOp", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.BuildWithoutChild();

	// The modifier base puts the null pose node in the empty child slot, so the AnimOp still has a pose to run on.
	const TArray<FUAFAnimOp*> AnimOps = Graph.Graph.Update();
	REQUIRE(AnimOps.Num() == 2);
	CHECK(AnimOps[0] == FUAFNullAnimOp::Get());
	CHECK(Graph.GetAnimOp() != nullptr);
}

TEST_CASE("FRotationWarpingNode.PartialWeightInstallsNoPoseBlend", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.Alpha.SetConstantValue(0.5f);
	Graph.Build<WarpingTests::FTestLeafNode>();

	// Rotation Warping only rewrites the root motion, so it applies the weight inside its own AnimOp.
	// A duplicate and a blend of the whole pose would show up as a third queued AnimOp.
	const TArray<FUAFAnimOp*> AnimOps = Graph.Graph.Update();
	REQUIRE(AnimOps.Num() == 2);
	CHECK(AnimOps[1]->GetStruct() == FUAFRotationWarpingAnimOp::StaticStruct());
}

TEST_CASE("FRotationWarpingNode.AlphaDrivesTheAnimOpWeight", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.Alpha.SetConstantValue(0.25f);
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->Alpha == 0.25f);
}

TEST_CASE("FRotationWarpingNode.AlphaClampsToUnitRange", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.Alpha.SetConstantValue(2.5f);
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	// The AnimOp slerps by this value, so a weight above 1 would overshoot the target.
	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->Alpha == 1.0f);
}

TEST_CASE("FRotationWarpingNode.DefaultsRunAtFullWeight", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(FAnimWeight::IsFullWeight(AnimOp->Alpha));
}

TEST_CASE("FRotationWarpingNode.DisabledBoolZeroesTheWeight", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.AlphaInputType = EAnimAlphaInputType::Bool;
	Graph.Desc.bEnabled.SetConstantValue(false);
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	// The AnimOp returns early at zero weight, so a switched off node costs nothing.
	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK_FALSE(FAnimWeight::IsRelevant(AnimOp->Alpha));
}

TEST_CASE("FRotationWarpingNode.BoolTogglesThroughAFade", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.AlphaInputType = EAnimAlphaInputType::Bool;
	Graph.Desc.bEnabled.SetConstantValue(false);
	Graph.Desc.BlendSettings.BlendInTime = 1.0f;
	Graph.Desc.BlendSettings.BlendOutTime = 1.0f;
	Graph.Build<WarpingTests::FTestLeafNode>();

	Graph.Graph.Update();
	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK_FALSE(FAnimWeight::IsRelevant(AnimOp->Alpha));

	Graph.Desc.bEnabled.SetConstantValue(true);

	// Part way through the fade the AnimOp runs at a partial weight.
	Graph.Graph.Update(0.25f);
	const float FadingAlpha = AnimOp->Alpha;
	CHECK(FAnimWeight::IsRelevant(FadingAlpha));
	CHECK_FALSE(FAnimWeight::IsFullWeight(FadingAlpha));

	// The fade keeps advancing toward the target and stops there.
	Graph.Graph.Update(0.25f);
	CHECK(AnimOp->Alpha > FadingAlpha);

	Graph.Graph.Update(1.0f);
	CHECK(FAnimWeight::IsFullWeight(AnimOp->Alpha));
}

TEST_CASE("FRotationWarpingNode.CurveInputTypeReachesTheAnimOp", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	// The node resolves the label once and hands the name to the AnimOp, which reads the value during evaluation.
	TStrongObjectPtr<UAbstractSkeletonLabelCollection> Collection(NewObject<UAbstractSkeletonLabelCollection>());
	REQUIRE(Collection->AddLabel(AlphaAttributeName, FFloatAnimationAttribute::StaticStruct()));

	FRotationWarpingGraph Graph;
	Graph.Desc.AlphaInputType = EAnimAlphaInputType::Curve;
	Graph.Desc.AlphaAttribute.LabelReference = FUAFLabelReference(Collection.Get(), Collection->GetLabels()[0].Guid);
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->bUseAlphaAttribute);
	CHECK(AnimOp->AlphaAttributeName == AlphaAttributeName);
}

TEST_CASE("FRotationWarpingNode.ClampsBoundSettings", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	FRotationWarpingGraph Graph;
	Graph.Desc.MinScaleRatio.SetConstantValue(2.0f);
	Graph.Desc.MaxScaleRatio.SetConstantValue(1.0f);
	Graph.Desc.SpringSmoothingTime.SetConstantValue(-1.0f);
	Graph.Desc.TurnPredictionTime.SetConstantValue(-1.0f);
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update();

	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->MinScaleRatio == 2.0f);
	CHECK(AnimOp->MaxScaleRatio == 2.0f);
	CHECK(AnimOp->SpringSmoothingTime == 0.0f);
	CHECK(AnimOp->TurnPredictionTime == 0.0f);

	Graph.Desc.MinScaleRatio.SetConstantValue(-1.0f);
	Graph.Graph.Update();
	CHECK(AnimOp->MinScaleRatio == 0.0f);
}

TEST_CASE("FRotationWarpingNode.NeedsTheClipsOwnTimelineToPredict", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	// The leaf has a timeline but gives no root motion, so there is no clip to pair the timeline with.
	FRotationWarpingGraph Graph;
	Graph.Build<WarpingTests::FTestTimelineLeafNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFRotationWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->Timeline == nullptr);
	CHECK(AnimOp->RootMotionProvider == nullptr);
	CHECK(AnimOp->DeltaTime == DeltaTime);
}

namespace UE::UAF::RotationWarpingTests
{
// A leaf that gives root motion and its own timeline, as a sequence player does.
class FTestClipLeafNode : public FUAFAnimNode, public IUAFRootMotionProvider, public IUAFAnimNodeTimeline
{
public:
	explicit FTestClipLeafNode(FUAFAnimGraphUpdateContext& Context)
		: FUAFAnimNode(Context)
	{
		InitializeAs<FTestClipLeafNode>(Context);
	}

	// IUAFRootMotionProvider impl
	virtual FTransform ExtractRootMotion(float StartTime, float InDeltaTime, bool bAllowLooping) const override
	{
		return FTransform::Identity;
	}

	// IUAFAnimNodeTimeline impl
	virtual void GetTimelineState(FUAFAnimNodeTimelineState& OutTimelineState) const override
	{
		OutTimelineState.Duration = 1.0f;
	}

	virtual void* GetInterface(FUAFAnimNodeInterfaceId Id, FUAFAnimNodeVisitorStack& VisitorStack) override
	{
		if (Id == IUAFRootMotionProvider::InterfaceId)
		{
			return static_cast<IUAFRootMotionProvider*>(this);
		}
		if (Id == IUAFAnimNodeTimeline::InterfaceId)
		{
			return static_cast<IUAFAnimNodeTimeline*>(this);
		}
		return FUAFAnimNode::GetInterface(Id, VisitorStack);
	}
};

// A modifier that gives its child's root motion as its own, as Mirror does.
// With bAnswersTimeline it also reports a timeline of its own, as Mirror does with phase mirroring, and otherwise passes that query to the child.
class FTestRootMotionWrapperNode : public FUAFModifierAnimNode, public IUAFRootMotionProvider, public IUAFAnimNodeTimeline
{
public:
	FTestRootMotionWrapperNode(FUAFAnimGraphUpdateContext& Context, const FUAFAnimNodePtr& Child, bool bInAnswersTimeline)
		: FUAFModifierAnimNode(Context)
		, bAnswersTimeline(bInAnswersTimeline)
	{
		InitializeAs<FTestRootMotionWrapperNode>(Context);
		InitializeModifier(Context, Child);
	}

	// IUAFAnimNodeTimeline impl
	virtual void GetTimelineState(FUAFAnimNodeTimelineState& OutTimelineState) const override
	{
		OutTimelineState.Duration = 2.0f;
	}

	// IUAFRootMotionProvider impl
	virtual FTransform ExtractRootMotion(float StartTime, float InDeltaTime, bool bAllowLooping) const override
	{
		return FTransform::Identity;
	}

	virtual void* GetInterface(FUAFAnimNodeInterfaceId Id, FUAFAnimNodeVisitorStack& VisitorStack) override
	{
		if (Id == IUAFRootMotionProvider::InterfaceId)
		{
			return static_cast<IUAFRootMotionProvider*>(this);
		}
		if (bAnswersTimeline && Id == IUAFAnimNodeTimeline::InterfaceId)
		{
			return static_cast<IUAFAnimNodeTimeline*>(this);
		}
		return FUAFModifierAnimNode::GetInterface(Id, VisitorStack);
	}

	bool bAnswersTimeline = false;
};
}

TEST_CASE("FRotationWarpingNode.PredictsThroughARootMotionWrapper", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarpingTests;

	// The wrapper's root motion is the one to keep, since it changes the clip's, and the timeline is the clip's.
	// A wrapper's own timeline can be a blend's, so it is passed over even when the wrapper reports one.
	const bool bWrapperAnswersTimeline = GENERATE(false, true);
	CAPTURE(bWrapperAnswersTimeline);

	WarpingTests::FNodeTestGraph Graph(false);
	Graph.Build([bWrapperAnswersTimeline](FUAFAnimGraphUpdateContext& Context)
	{
		FUAFAnimNodePtr Clip = MakeAnimNode<FTestClipLeafNode>(Context);
		return MakeAnimNode<FTestRootMotionWrapperNode>(Context, Clip, bWrapperAnswersTimeline);
	});

	FUAFAnimNode* RootNode = Graph.Root;
	FTestRootMotionWrapperNode* Wrapper = static_cast<FTestRootMotionWrapperNode*>(RootNode);
	FUAFAnimNode* ChildNode = Wrapper->GetChild();
	FTestClipLeafNode* Clip = static_cast<FTestClipLeafNode*>(ChildNode);
	REQUIRE(Clip != nullptr);

	const IUAFRootMotionProvider* RootMotionProvider = nullptr;
	const IUAFAnimNodeTimeline* Timeline = nullptr;
	CHECK(Warping::FindPredictionSource(*Wrapper, RootMotionProvider, Timeline));
	CHECK(RootMotionProvider == static_cast<const IUAFRootMotionProvider*>(Wrapper));
	CHECK(Timeline == static_cast<const IUAFAnimNodeTimeline*>(Clip));
}
