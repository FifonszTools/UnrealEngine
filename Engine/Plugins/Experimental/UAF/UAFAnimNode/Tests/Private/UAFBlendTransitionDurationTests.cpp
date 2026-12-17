// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "UAF/AnimNodeCore/IUAFTransitionNode.h"
#include "UAF/AnimNodes/UAFDeadBlendTransitionNode.h"
#include "UAF/AnimNodes/UAFInertialBlendTransitionNode.h"
#include "UAF/AnimNodes/UAFNullPoseNode.h"
#include "UAFAssetParameterOverrideTestUtils.h"

#include <catch2/catch_test_macros.hpp>

namespace UE::UAF::Tests::BlendTransitionDurationTests
{
	static constexpr float UpdateDeltaTime = 0.1f;
	static const FName BlendTimeName = TEXT("BlendTime");

	// Binds InDesc's Duration to a float variable of the host of InGraph.
	// The variable holds InBlendTime.
	template<typename DescType>
	static void BindDuration(AssetParameterOverrideTests::FOverrideTestGraph& InGraph, DescType& InDesc, float InBlendTime)
	{
		UUAFSharedVariables* HostAsset = InGraph.MakeHost({ { BlendTimeName, EPropertyBagPropertyType::Float, EUAFVariableScope::Internal } });
		AssetParameterOverrideTests::FFixture::GetVariableDefaults(*HostAsset).SetValueFloat(BlendTimeName, InBlendTime);
		InGraph.Host.InitializeFromAsset(HostAsset, nullptr);
		InDesc.Duration.SetBinding(AssetParameterOverrideTests::MakeVariableBinding(HostAsset, BlendTimeName));
	}

	// Updates the transition at the root of InGraph InNumUpdates times and reports whether it is complete.
	static bool UpdateAndIsComplete(AssetParameterOverrideTests::FOverrideTestGraph& InGraph, int32 InNumUpdates)
	{
		for (int32 Update = 0; Update < InNumUpdates; ++Update)
		{
			FUAFAnimGraphUpdateContext Context(nullptr, &InGraph.Host, InGraph.GCReferences, UpdateDeltaTime);
			UpdateGraph(Context, *InGraph.Root);
		}

		const IUAFTransitionNode* Transition = Cast<IUAFTransitionNode>(InGraph.Root.GetReference());
		REQUIRE(Transition != nullptr);
		return Transition->IsComplete();
	}

	// A bound Duration sets both the duration that DescType reports and the length of the transition it makes.
	template<typename DescType>
	static void CheckBoundDurationIsUsed()
	{
		// The bound duration is longer than the constant, so a transition that reads the constant completes too early.
		constexpr float BoundDuration = 0.6f;

		AssetParameterOverrideTests::FOverrideTestGraph Graph;
		DescType Desc;
		REQUIRE(Desc.Duration.GetConstantValue() < 0.4f);
		BindDuration(Graph, Desc, BoundDuration);
		{
			FUAFAnimGraphUpdateContext Context(nullptr, &Graph.Host, Graph.GCReferences, 0.0f);
			CHECK(Desc.GetDuration(Context) == BoundDuration);
			Graph.Root = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), MakeAnimNode<FUAFNullPoseNode>(Context));
		}

		CHECK_FALSE(UpdateAndIsComplete(Graph, 4));
		CHECK(UpdateAndIsComplete(Graph, 4));
	}

	// A Duration of zero or less makes DescType give the target instead of a transition.
	template<typename DescType>
	static void CheckNonPositiveDurationGivesTheTarget(bool bInBind, float InDuration)
	{
		AssetParameterOverrideTests::FOverrideTestGraph Graph;
		DescType Desc;
		if (bInBind)
		{
			BindDuration(Graph, Desc, InDuration);
		}
		else
		{
			Desc.Duration = InDuration;
		}

		FUAFAnimGraphUpdateContext Context(nullptr, &Graph.Host, Graph.GCReferences, 0.0f);
		CHECK(Desc.GetDuration(Context) == InDuration);
		const FUAFAnimNodePtr Target = MakeAnimNode<FUAFNullPoseNode>(Context);
		FUAFAnimNodePtr Transition = Desc.CreateInstance(Context, MakeAnimNode<FUAFNullPoseNode>(Context), Target);
		CHECK(Transition == Target);
	}
}

TEST_CASE("FUAFInertialBlendTransitionDesc.BoundDurationIsUsed", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckBoundDurationIsUsed<UE::UAF::FUAFInertialBlendTransitionDesc>();
}

TEST_CASE("FUAFDeadBlendTransitionDesc.BoundDurationIsUsed", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckBoundDurationIsUsed<UE::UAF::FUAFDeadBlendTransitionDesc>();
}

TEST_CASE("FUAFInertialBlendTransitionDesc.ZeroDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckNonPositiveDurationGivesTheTarget<UE::UAF::FUAFInertialBlendTransitionDesc>(false, 0.0f);
}

TEST_CASE("FUAFDeadBlendTransitionDesc.ZeroDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckNonPositiveDurationGivesTheTarget<UE::UAF::FUAFDeadBlendTransitionDesc>(false, 0.0f);
}

TEST_CASE("FUAFInertialBlendTransitionDesc.BoundNegativeDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckNonPositiveDurationGivesTheTarget<UE::UAF::FUAFInertialBlendTransitionDesc>(true, -1.0f);
}

TEST_CASE("FUAFDeadBlendTransitionDesc.BoundNegativeDurationGivesTheTarget", "[UAF][UAFAnimNode][unit][MustPass]")
{
	UE::UAF::Tests::BlendTransitionDurationTests::CheckNonPositiveDurationGivesTheTarget<UE::UAF::FUAFDeadBlendTransitionDesc>(true, -1.0f);
}
