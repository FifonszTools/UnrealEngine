// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "Mass/EntityView.h"
#include "SceneGraphMass/SceneGraphTestFixtures.h"
#include "SceneGraphMassCVarNames.h"
#include "TransformEntityComponent.h"

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Transform.EndFrame"

namespace SceneGraphTransformEndFrameTests
{

/** Client-side frame structure: a dedicated server continues the SceneGraph EndFrame window from the tick end. */
constexpr EAutomationTestFlags WorldTestFlags = SceneGraphTestFixtures::WorldTestFlags & ~EAutomationTestFlags::ServerContext;

/**
 * Records the last computed global location of a transform component from a function node in the Post phase of the world's EndFrame window.
 * The read does not recompute a pending transform, so it tells whether the transform computation reached the component ahead of the node.
 * The node shares its state with this scope, so a node that outlives it by a pending removal touches nothing on the stack.
 * Unregisters on destruction.
 */
struct FScopedEndFrameTransformRecorder final
{
	struct FState
	{
		TWeakObjectPtr<verse::transform_component> TransformComponent;
		FVector Location = FVector::ZeroVector;
		int32 ExecutionCount = 0;

		void Record()
		{
			if (const verse::transform_component* Component = TransformComponent.Get())
			{
				Location = Component->GetGlobalFTransformDirect().GetLocation();
				++ExecutionCount;
			}
		}
	};

	FScopedEndFrameTransformRecorder(TNotNull<UWorldExecutionSubsystem*> ExecutionSubsystem, TNotNull<verse::transform_component*> InTransformComponent)
		: State(MakeShared<FState>())
	{
		State->TransformComponent = InTransformComponent;
		Connector = ExecutionSubsystem->GetEndFrame()->GetPostPhase().RegisterFunction(FName("SceneGraphTransformTests_EndFrameRecorder")
			, [SharedState = State](float /*DeltaTime*/)
			{
				SharedState->Record();
			});
	}

	~FScopedEndFrameTransformRecorder()
	{
		FExecutionManager::Get().Unregister(Connector);
	}

	TSharedRef<FState> State;
	FUpdateConnector Connector;
};

} // namespace SceneGraphTransformEndFrameTests

/**
 * The EndFrame window computes the child of a parent moved since the previous send before the nodes of its Post phase run.
 * The subtree is assembled before it joins the scene, so the child initializes before its entity has a world.
 * The entities have no Mass representation: the node reads the transform component's last computed transform.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphTransformEndFrameMovedParentTest, UE_TEST_NAME_ROOT ".ReadsChildOfMovedParent"
	, SceneGraphTransformEndFrameTests::WorldTestFlags)
bool FSceneGraphTransformEndFrameMovedParentTest::RunTest(const FString& Parameters)
{
	// Mass rendering sets SceneGraph.CreateMassEntityOverride, which keeps Mass entities on whatever SceneGraph.CreateMassEntity says.
	const SceneGraphTestFixtures::FScopedBoolCVar DisableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, false};
	SceneGraphTestFixtures::FSceneGraphGameWorldFixture Fixture;
	const SceneGraphTestFixtures::FScopedBoolCVar DisableMassEntities{TEXT("SceneGraph.CreateMassEntity"), false};
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UWorldExecutionSubsystem* ExecutionSubsystem = World->GetSubsystem<UWorldExecutionSubsystem>();
	UTEST_NOT_NULL(TEXT("The world has an execution subsystem"), ExecutionSubsystem);
	UTEST_NOT_NULL(TEXT("The world has an EndFrame window"), ExecutionSubsystem->GetEndFrame());

	verse::entity* Parent = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	if (!Parent || !Child)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Parenting the child succeeds"), Parent->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("Adding the parent to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Parent }));
	verse::transform_component* ParentTransform = Parent->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The parent has a transform component"), ParentTransform);
	UTEST_NOT_NULL(TEXT("The child has a transform component"), ChildTransform);

	const SceneGraphTransformEndFrameTests::FScopedEndFrameTransformRecorder Recorder(ExecutionSubsystem, ChildTransform);

	// A send and the engine's begin-frame step, which places the recorder node in the EndFrame window.
	World->SendAllEndOfFrameUpdates();
	FExecutionManager::Get().Execute(0.01f);

	const FTransform MovedTransform(FVector(100.0, 200.0, 300.0));
	ParentTransform->SetGlobalFTransform(MovedTransform);
	const int32 ExecutionCountBeforeSend = Recorder.State->ExecutionCount;
	World->SendAllEndOfFrameUpdates();

	UTEST_EQUAL(TEXT("The send ran the recorder node once"), Recorder.State->ExecutionCount, ExecutionCountBeforeSend + 1);
	const bool bComputed = Recorder.State->Location.Equals(MovedTransform.GetLocation());
	TestTrue(TEXT("The Post phase of the send that follows the parent's move reads the child at its moved location"), bComputed);

	UTEST_FALSE(TEXT("The child has no Mass entity"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
	UTEST_TRUE(TEXT("Removing the parent from the scene succeeds"), Parent->RemoveFromParentNative());
	return bComputed;
}

/**
 * A subtree removed from the scene and added back is computed by the EndFrame window like one that joins for the first time.
 * Removal uninitializes the transform dependency, so the second scene entry registers the child's propagation node again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphTransformEndFrameReaddedSubtreeTest, UE_TEST_NAME_ROOT ".ReadsChildOfReaddedSubtree"
	, SceneGraphTransformEndFrameTests::WorldTestFlags)
bool FSceneGraphTransformEndFrameReaddedSubtreeTest::RunTest(const FString& Parameters)
{
	// Mass rendering sets SceneGraph.CreateMassEntityOverride, which keeps Mass entities on whatever SceneGraph.CreateMassEntity says.
	const SceneGraphTestFixtures::FScopedBoolCVar DisableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, false};
	SceneGraphTestFixtures::FSceneGraphGameWorldFixture Fixture;
	const SceneGraphTestFixtures::FScopedBoolCVar DisableMassEntities{TEXT("SceneGraph.CreateMassEntity"), false};
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UWorldExecutionSubsystem* ExecutionSubsystem = World->GetSubsystem<UWorldExecutionSubsystem>();
	UTEST_NOT_NULL(TEXT("The world has an execution subsystem"), ExecutionSubsystem);
	UTEST_NOT_NULL(TEXT("The world has an EndFrame window"), ExecutionSubsystem->GetEndFrame());

	verse::entity* Parent = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	if (!Parent || !Child)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Parenting the child succeeds"), Parent->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("Adding the parent to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Parent }));
	World->SendAllEndOfFrameUpdates();
	FExecutionManager::Get().Execute(0.01f);

	verse::transform_component* ParentTransform = Parent->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The parent has a transform component"), ParentTransform);
	UTEST_NOT_NULL(TEXT("The child has a transform component"), ChildTransform);

	UTEST_TRUE(TEXT("Removing the parent from the scene succeeds"), Parent->RemoveFromParentNative());
	UTEST_FALSE(TEXT("Removal uninitializes the child's transform component"), ChildTransform->IsInitialized().IsSet());
	UTEST_TRUE(TEXT("Adding the parent to the scene again succeeds"), Fixture.RootEntity->AddEntitiesNative({ Parent }));

	const SceneGraphTransformEndFrameTests::FScopedEndFrameTransformRecorder Recorder(ExecutionSubsystem, ChildTransform);

	// A send and the engine's begin-frame step, which places the recorder node in the EndFrame window.
	World->SendAllEndOfFrameUpdates();
	FExecutionManager::Get().Execute(0.01f);

	const FTransform MovedTransform(FVector(100.0, 200.0, 300.0));
	ParentTransform->SetGlobalFTransform(MovedTransform);
	const int32 ExecutionCountBeforeSend = Recorder.State->ExecutionCount;
	World->SendAllEndOfFrameUpdates();

	UTEST_EQUAL(TEXT("The send ran the recorder node once"), Recorder.State->ExecutionCount, ExecutionCountBeforeSend + 1);
	const bool bComputed = Recorder.State->Location.Equals(MovedTransform.GetLocation());
	TestTrue(TEXT("The Post phase of the send that follows the parent's move reads the child at its moved location"), bComputed);

	UTEST_FALSE(TEXT("The child has no Mass entity"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
	UTEST_TRUE(TEXT("Removing the parent from the scene succeeds"), Parent->RemoveFromParentNative());
	return bComputed;
}

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
