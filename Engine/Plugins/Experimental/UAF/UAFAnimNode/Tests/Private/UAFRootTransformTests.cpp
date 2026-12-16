// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Misc/MemStack.h"
#include "UAFWarpingTestFixtures.h"
#include "UAF/AnimNodes/UAFOffsetRootBoneNode.h"
#include "UAF/AnimNodes/UAFRootTransform.h"
#include "UAF/AnimNodes/UAFRotationWarpingNode.h"
#include "UAF/AnimOps/UAFOffsetRootBoneAnimOp.h"
#include "UAF/AnimOps/UAFRotationWarpingAnimOp.h"

#include <catch2/catch_test_macros.hpp>

namespace UE::UAF::RootTransformTests
{
	using WarpingTests::DeltaTime;
	using WarpingTests::FNodeTestGraph;
	using WarpingTests::FRootMotionPoseFixture;
	using WarpingTests::FTestLeafNode;
	using WarpingTests::GetInstalledAnimOp;
	using WarpingTests::MeshTransform;
	using WarpingTests::SetSimulatedRoot;
	using WarpingTests::SimulatedRoot;
	using WarpingTests::Tolerance;

	static const FTransform InnerSimulatedRoot(FQuat(FVector::UpVector, 1.1), FVector(90.0, 230.0, 0.0));
	static const FTransform RootMotionDelta(FVector(10.0, 0.0, 0.0));

	// Records whether an Offset Root Bone scope is visible during its update, and when it updated.
	class FScopeObserverNode : public FUAFAnimNode
	{
	public:
		FScopeObserverNode(FUAFAnimGraphUpdateContext& Context, int32& InUpdateCounter)
			: FUAFAnimNode(Context)
			, UpdateCounter(InUpdateCounter)
		{
			InitializeAs<FScopeObserverNode>(Context);
			SetPostAnimOp(&PostOp);
		}

		bool bSawRootOffset = false;
		int32 UpdateOrder = INDEX_NONE;
		Tests::FUAFDummyPostAnimOp PostOp;

	protected:
		virtual void PreUpdate(FUAFAnimGraphUpdateContext& Context) override
		{
			bSawRootOffset = Context.FindScoped<FRootOffsetScope>() != nullptr;
			UpdateOrder = UpdateCounter++;
		}

	private:
		int32& UpdateCounter;
	};

	// Updates two children side by side and blends nothing.
	class FTestPairNode : public FUAFAnimNode
	{
	public:
		FTestPairNode(FUAFAnimGraphUpdateContext& Context, const FUAFAnimNodePtr& InFirst, const FUAFAnimNodePtr& InSecond)
			: FUAFAnimNode(Context)
			, PostOp(2)
		{
			InitializeAs<FTestPairNode>(Context);
			AddChild(InFirst);
			AddChild(InSecond);
			SetPostAnimOp(&PostOp);
		}

		Tests::FUAFDummyPostAnimOp PostOp;
	};

	[[nodiscard]] static FTransform GetRotationWarpingRoot(FUAFAnimNode* InRotationWarping)
	{
		const FUAFRotationWarpingAnimOp* AnimOp = GetInstalledAnimOp<FUAFRotationWarpingAnimOp>(InRotationWarping);
		REQUIRE(AnimOp != nullptr);
		return AnimOp->RootBoneTransform;
	}

	// Builds an Offset Root Bone over a Rotation Warping node over a leaf, and returns the Rotation Warping node.
	[[nodiscard]] static FUAFAnimNode* BuildOffsetRootBoneOverRotationWarping(FNodeTestGraph& Graph, const FUAFOffsetRootBoneNodeDesc& InOffsetRootBoneDesc, const FUAFRotationWarpingNodeDesc& InRotationWarpingDesc)
	{
		FUAFAnimNode* RotationWarping = nullptr;
		Graph.Build([&InOffsetRootBoneDesc, &InRotationWarpingDesc, &RotationWarping](FUAFAnimGraphUpdateContext& Context)
		{
			FUAFAnimNodePtr RotationWarpingNode = MakeAnimNode<FRotationWarpingNode>(Context, InRotationWarpingDesc, MakeAnimNode<FTestLeafNode>(Context));
			RotationWarping = RotationWarpingNode.GetReference();
			return MakeAnimNode<FUAFOffsetRootBoneNode>(Context, InOffsetRootBoneDesc, RotationWarpingNode);
		});
		return RotationWarping;
	}
}

TEST_CASE("UAFRootTransform.GetMeshTransformWorldReturnsIdentityForNull", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	CHECK(GetMeshTransformWorld(nullptr).Equals(FTransform::Identity, Tolerance));
}

TEST_CASE("FRotationWarpingNode.WithoutAMeshTransformComponentUsesIdentity", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	// The instance is not a module instance, so the node resolves no mesh transform component.
	FNodeTestGraph Graph(/*bInWithModuleInstance=*/false);
	Graph.Build([&RotationWarpingDesc](FUAFAnimGraphUpdateContext& Context)
	{
		return MakeAnimNode<FRotationWarpingNode>(Context, RotationWarpingDesc, MakeAnimNode<FTestLeafNode>(Context));
	});
	Graph.Update(DeltaTime);

	CHECK(GetRotationWarpingRoot(Graph.Root.GetReference()).Equals(FTransform::Identity, Tolerance));
}

TEST_CASE("FRotationWarpingNode.WithoutOffsetRootBoneUsesTheMeshTransform", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	Graph.Build([&RotationWarpingDesc](FUAFAnimGraphUpdateContext& Context)
	{
		return MakeAnimNode<FRotationWarpingNode>(Context, RotationWarpingDesc, MakeAnimNode<FTestLeafNode>(Context));
	});
	Graph.Update(DeltaTime);

	CHECK(GetRotationWarpingRoot(Graph.Root.GetReference()).Equals(MeshTransform, Tolerance));
}

TEST_CASE("FUAFOffsetRootBoneNode.ReadsTheMeshTransformComponent", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	Graph.Build([&OffsetRootBoneDesc](FUAFAnimGraphUpdateContext& Context)
	{
		return MakeAnimNode<FUAFOffsetRootBoneNode>(Context, OffsetRootBoneDesc, MakeAnimNode<FTestLeafNode>(Context));
	});

	Graph.Update(DeltaTime);
	const FUAFOffsetRootBoneAnimOp* AnimOp = GetInstalledAnimOp<FUAFOffsetRootBoneAnimOp>(Graph.Root);
	REQUIRE(AnimOp != nullptr);
	CHECK(AnimOp->MeshComponentTransformWorld.Equals(MeshTransform, Tolerance));

	// The mesh moves between frames.
	const FTransform MovedMesh = MeshTransform * FTransform(FVector(25.0, 0.0, 0.0));
	Graph.SetMeshTransform(MovedMesh);
	Graph.Update(DeltaTime);
	CHECK(AnimOp->MeshComponentTransformWorld.Equals(MovedMesh, Tolerance));
}

TEST_CASE("FRotationWarpingNode.UnderAnInactiveOffsetRootBoneUsesTheMeshTransform", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	FUAFAnimNode* RotationWarping = BuildOffsetRootBoneOverRotationWarping(Graph, OffsetRootBoneDesc, RotationWarpingDesc);

	// The Offset Root Bone has not evaluated yet, so it reports the mesh.
	Graph.Update(DeltaTime);

	CHECK(GetRotationWarpingRoot(RotationWarping).Equals(MeshTransform, Tolerance));
}

TEST_CASE("FRotationWarpingNode.UnderAnOffsetRootBoneUsesItsSimulatedRoot", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	FUAFAnimNode* RotationWarping = BuildOffsetRootBoneOverRotationWarping(Graph, OffsetRootBoneDesc, RotationWarpingDesc);

	REQUIRE(SetSimulatedRoot(Graph.Root.GetReference(), SimulatedRoot));
	Graph.Update(DeltaTime);

	CHECK(GetRotationWarpingRoot(RotationWarping).Equals(SimulatedRoot, Tolerance));
}

TEST_CASE("FRotationWarpingNode.UnderAnOffsetRootBoneSeesTheRootTheOpSimulatedLastFrame", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	FMemMark MemMark(FMemStack::Get());

	FRootMotionPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	// A scaled mesh shows that the simulated root keeps the mesh scale.
	const FTransform ScaledMesh(MeshTransform.GetRotation(), MeshTransform.GetTranslation(), FVector(2.0));

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(ScaledMesh);
	FUAFAnimNode* RotationWarping = BuildOffsetRootBoneOverRotationWarping(Graph, OffsetRootBoneDesc, RotationWarpingDesc);

	Graph.Update(DeltaTime);
	FUAFOffsetRootBoneAnimOp* OffsetRootBoneOp = GetInstalledAnimOp<FUAFOffsetRootBoneAnimOp>(Graph.Root);
	REQUIRE(OffsetRootBoneOp != nullptr);

	static_cast<void>(Fixture.Evaluate(*OffsetRootBoneOp, RootMotionDelta));
	const FTransform EvaluatedRoot = OffsetRootBoneOp->GetSimulatedRootTransformWorld();
	REQUIRE_FALSE(EvaluatedRoot.Equals(ScaledMesh, Tolerance));

	Graph.Update(DeltaTime);

	const FTransform RotationWarpingRoot = GetRotationWarpingRoot(RotationWarping);
	CHECK(RotationWarpingRoot.Equals(EvaluatedRoot, Tolerance));
	CHECK(RotationWarpingRoot.GetScale3D().Equals(ScaledMesh.GetScale3D(), Tolerance));
}

TEST_CASE("FUAFOffsetRootBoneNode.AlphaZeroReportsTheMeshToTheSubtree", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	FMemMark MemMark(FMemStack::Get());

	FRootMotionPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	OffsetRootBoneDesc.Alpha.SetConstantValue(0.0f);
	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	FUAFAnimNode* RotationWarping = BuildOffsetRootBoneOverRotationWarping(Graph, OffsetRootBoneDesc, RotationWarpingDesc);

	// The update before an Alpha 0 evaluation still reports the last offset.
	REQUIRE(SetSimulatedRoot(Graph.Root.GetReference(), SimulatedRoot));
	Graph.Update(DeltaTime);
	CHECK(GetRotationWarpingRoot(RotationWarping).Equals(SimulatedRoot, Tolerance));

	FUAFOffsetRootBoneAnimOp* OffsetRootBoneOp = GetInstalledAnimOp<FUAFOffsetRootBoneAnimOp>(Graph.Root);
	REQUIRE(OffsetRootBoneOp != nullptr);
	static_cast<void>(Fixture.Evaluate(*OffsetRootBoneOp, RootMotionDelta));

	Graph.Update(DeltaTime);
	CHECK(GetRotationWarpingRoot(RotationWarping).Equals(MeshTransform, Tolerance));
}

TEST_CASE("FRotationWarpingNode.TheNearestOffsetRootBoneWins", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	const FUAFRotationWarpingNodeDesc RotationWarpingDesc;
	FUAFAnimNode* RotationWarping = nullptr;
	FUAFAnimNode* InnerOffsetRootBone = nullptr;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	Graph.Build([&OffsetRootBoneDesc, &RotationWarpingDesc, &RotationWarping, &InnerOffsetRootBone](FUAFAnimGraphUpdateContext& Context)
	{
		FUAFAnimNodePtr RotationWarpingNode = MakeAnimNode<FRotationWarpingNode>(Context, RotationWarpingDesc, MakeAnimNode<FTestLeafNode>(Context));
		RotationWarping = RotationWarpingNode.GetReference();
		FUAFAnimNodePtr InnerNode = MakeAnimNode<FUAFOffsetRootBoneNode>(Context, OffsetRootBoneDesc, RotationWarpingNode);
		InnerOffsetRootBone = InnerNode.GetReference();
		return MakeAnimNode<FUAFOffsetRootBoneNode>(Context, OffsetRootBoneDesc, InnerNode);
	});

	REQUIRE(SetSimulatedRoot(Graph.Root.GetReference(), SimulatedRoot));
	REQUIRE(SetSimulatedRoot(InnerOffsetRootBone, InnerSimulatedRoot));
	Graph.Update(DeltaTime);

	CHECK(GetRotationWarpingRoot(RotationWarping).Equals(InnerSimulatedRoot, Tolerance));
}

TEST_CASE("FUAFOffsetRootBoneNode.TheScopeEndsWithItsSubtree", "[UAF][UAFAnimNode][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::RootTransformTests;

	const FUAFOffsetRootBoneNodeDesc OffsetRootBoneDesc;
	int32 UpdateCounter = 0;
	FScopeObserverNode* Inside = nullptr;
	FScopeObserverNode* Outside = nullptr;

	FNodeTestGraph Graph;
	Graph.SetMeshTransform(MeshTransform);
	Graph.Build([&OffsetRootBoneDesc, &UpdateCounter, &Inside, &Outside](FUAFAnimGraphUpdateContext& Context)
	{
		FUAFAnimNodePtr InsideNode = MakeAnimNode<FScopeObserverNode>(Context, UpdateCounter);
		Inside = static_cast<FScopeObserverNode*>(InsideNode.GetReference());
		FUAFAnimNodePtr OutsideNode = MakeAnimNode<FScopeObserverNode>(Context, UpdateCounter);
		Outside = static_cast<FScopeObserverNode*>(OutsideNode.GetReference());

		FUAFAnimNodePtr OffsetRootBone = MakeAnimNode<FUAFOffsetRootBoneNode>(Context, OffsetRootBoneDesc, InsideNode);
		return MakeAnimNode<FTestPairNode>(Context, OffsetRootBone, OutsideNode);
	});
	Graph.Update(DeltaTime);

	// The sibling updates after the Offset Root Bone's subtree, so it would see a scope left on the stack.
	REQUIRE(Outside->UpdateOrder > Inside->UpdateOrder);
	CHECK(Inside->bSawRootOffset);
	CHECK_FALSE(Outside->bSawRootOffset);
}
