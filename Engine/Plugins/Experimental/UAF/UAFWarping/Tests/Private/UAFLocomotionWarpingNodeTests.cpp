// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "AnimNode/UAFLocomotionWarpingNode.h"
#include "AnimOps/UAFLocomotionWarpingAnimOp.h"
#include "UAF/AnimNodes/IUAFAnimNodeBlendSpacePlayer.h"
#include "UAFWarpingClipTestFixtures.h"
#include "UAFWarpingTestFixtures.h"

#include <catch2/catch_test_macros.hpp>

namespace UE::UAF::LocomotionWarpingNodeTests
{
static constexpr float DeltaTime = 1.0f / 30.0f;

// A leaf that plays a clip whose travel turns a quarter turn at half a second, giving both its root motion and its time.
class FTestTurningClipNode : public FUAFAnimNode, public IUAFRootMotionProvider, public IUAFAnimNodeTimeline
{
public:
	explicit FTestTurningClipNode(FUAFAnimGraphUpdateContext& Context)
		: FUAFAnimNode(Context)
	{
		InitializeAs<FTestTurningClipNode>(Context);
		SetPostAnimOp(&PostOp);

		WarpingClipTests::MakeQuarterTurnClip(Clip);
	}

	// IUAFRootMotionProvider impl
	virtual FTransform ExtractRootMotion(float StartTime, float InDeltaTime, bool bAllowLooping) const override
	{
		return Clip.ExtractRootMotion(StartTime, InDeltaTime, bAllowLooping);
	}

	// IUAFAnimNodeTimeline impl
	virtual void GetTimelineState(FUAFAnimNodeTimelineState& OutTimelineState) const override
	{
		Clip.GetTimelineState(OutTimelineState);
	}

	virtual void* GetInterface(FUAFAnimNodeInterfaceId Id, FUAFAnimNodeVisitorStack& VisitorStack) override
	{
		if (Id == IUAFAnimNodeTimeline::InterfaceId)
		{
			return static_cast<IUAFAnimNodeTimeline*>(this);
		}
		if (Id == IUAFRootMotionProvider::InterfaceId)
		{
			return static_cast<IUAFRootMotionProvider*>(this);
		}
		return FUAFAnimNode::GetInterface(Id, VisitorStack);
	}

	WarpingClipTests::FTestClip Clip;
	Tests::FUAFDummyPostAnimOp PostOp;
};

// Stands in for a blend space whose samples include the turning clip.
class FTestTurningBlendSpaceNode : public FTestTurningClipNode, public IUAFAnimNodeBlendSpacePlayer
{
public:
	explicit FTestTurningBlendSpaceNode(FUAFAnimGraphUpdateContext& Context)
		: FTestTurningClipNode(Context)
	{
		InitializeAs<FTestTurningBlendSpaceNode>(Context);
	}

	// IUAFAnimNodeBlendSpacePlayer impl
	virtual const UBlendSpace* GetBlendSpace() const override
	{
		return nullptr;
	}

	virtual const IUAFAnimNodeTimeline& GetTimeline() const override
	{
		return *this;
	}

	virtual void SetBlendParameters(const FVector& BlendParameters) override
	{
	}

	virtual void AddSampleModifier(FUAFAnimGraphUpdateContext& Context, TFunctionRef<FUAFAnimNodePtr(FUAFAnimGraphUpdateContext&, const FUAFAnimNodePtr&)> MakeModifier) override
	{
	}

	virtual void* GetInterface(FUAFAnimNodeInterfaceId Id, FUAFAnimNodeVisitorStack& VisitorStack) override
	{
		if (Id == IUAFAnimNodeBlendSpacePlayer::InterfaceId)
		{
			return static_cast<IUAFAnimNodeBlendSpacePlayer*>(this);
		}
		return FTestTurningClipNode::GetInterface(Id, VisitorStack);
	}
};

using FLocomotionWarpingGraph = WarpingClipTests::TModifierNodeTestGraph<FUAFLocomotionWarpingNodeDesc, FLocomotionWarpingNode, FUAFLocomotionWarpingAnimOp>;
}

TEST_CASE("FLocomotionWarpingNode.HandsTheAnimOpItsDescAndClampedSettings", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingNodeTests;

	FLocomotionWarpingGraph Graph;
	Graph.Desc.PelvisRotationAlpha.SetConstantValue(2.0f);
	Graph.Desc.StrideAlpha.SetConstantValue(-1.0f);
	Graph.Desc.MinTurnRadius.SetConstantValue(1.0f);
	Graph.Desc.WarpPlaneNormal.SetConstantValue(FVector(0.0, 0.0, 3.0));
	Graph.Build<WarpingTests::FTestLeafNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFLocomotionWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->SharedData == &Graph.Desc);
	CHECK(AnimOp->PelvisRotationAlpha == 1.0f);
	CHECK(AnimOp->StrideAlpha == 0.0f);
	CHECK(AnimOp->MinTurnRadius == 10.0f);
	CHECK(AnimOp->DeltaTime == DeltaTime);
	CHECK(AnimOp->WarpPlaneNormal.Equals(FVector::UpVector, 1.e-6));

	// A zero normal falls back to component Z.
	Graph.Desc.WarpPlaneNormal.SetConstantValue(FVector::ZeroVector);
	Graph.Graph.Update(DeltaTime);
	CHECK(AnimOp->WarpPlaneNormal.Equals(FVector::UpVector, 1.e-6));

	// The default trajectory is empty, so the warps relax instead of reading a speed of 0.
	CHECK_FALSE(AnimOp->bHasTrajectory);
}

TEST_CASE("FLocomotionWarpingNode.PredictedConsistencyFadesForAClipAboutToTurn", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingNodeTests;

	// The clip's turn measures 450 degrees per second, so a lower zero weight rate fades it completely.
	FLocomotionWarpingGraph Graph;
	Graph.Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::Predicted;
	Graph.Desc.DirectionChangeRateZeroWeight = 360.0f;
	Graph.Build<FTestTurningClipNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFLocomotionWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	REQUIRE_FALSE(AnimOp->PredictedRootMotion.SegmentDeltas.IsEmpty());
	const LocomotionWarping::FRootMotionRates Rates = LocomotionWarping::MeasurePredictedRootMotionRates(AnimOp->PredictedRootMotion, AnimOp->MinSpeed, FVector::UpVector);
	CHECK(LocomotionWarping::ComputeConsistencyWeight(Graph.Desc, Rates) == 0.0f);
}

TEST_CASE("FLocomotionWarpingNode.PredictedConsistencyIgnoresABlendSpace", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingNodeTests;

	// A blend space's first sample stands for none of the blended motion, so even a turning one is not predicted from.
	FLocomotionWarpingGraph Graph;
	Graph.Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::Predicted;
	Graph.Desc.DirectionChangeRateZeroWeight = 360.0f;
	Graph.Build<FTestTurningBlendSpaceNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFLocomotionWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->PredictedRootMotion.SegmentDeltas.IsEmpty());
}

TEST_CASE("FLocomotionWarpingNode.PredictedConsistencyNeedsTheClipsOwnRootMotion", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingNodeTests;

	// A timeline with no root motion behind it, as a blend that reports its own combined time.
	FLocomotionWarpingGraph Graph;
	Graph.Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::Predicted;
	Graph.Build<WarpingTests::FTestTimelineLeafNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFLocomotionWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->PredictedRootMotion.SegmentDeltas.IsEmpty());
}

TEST_CASE("FLocomotionWarpingNode.PredictedConsistencySkipsWhenNothingReadsIt", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingNodeTests;

	FLocomotionWarpingGraph Graph;
	Graph.Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::Predicted;
	Graph.Desc.bConsistencyAffectsStride = false;
	Graph.Desc.bConsistencyAffectsStrafe = false;
	Graph.Desc.bConsistencyAffectsArc = false;
	Graph.Build<FTestTurningClipNode>();
	Graph.Graph.Update(DeltaTime);

	const FUAFLocomotionWarpingAnimOp* AnimOp = Graph.GetAnimOp();
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->PredictedRootMotion.SegmentDeltas.IsEmpty());
}
