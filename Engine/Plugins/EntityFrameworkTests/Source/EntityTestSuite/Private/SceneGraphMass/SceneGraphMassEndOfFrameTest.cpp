// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreGlobals.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityTestUtils.h"
#include "ExecutionManager.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/Processor.h"
#include "MassCommonFragments.h"
#include "MassEndOfFrameSubsystem.h"
#include "MeshEntityComponent.h"
#include "Misc/CoreDelegates.h"
#include "Net/ReplicatedMovementHandler.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphMassTestTypes.h"
#include "SceneGraphTestFixtures.h"
#include "TransformEntityComponent.h"

#define TEST_NAME_ROOT "System.Engine.SceneGraph.Mass.EndOfFrame"

using SceneGraphTestFixtures::FSceneGraphGameWorldFixture;
using SceneGraphTestFixtures::FScopedBoolCVar;
/** Client-side frame structure: a dedicated server continues the SceneGraph EndFrame window from the tick end, where these tests expect no pass. */
constexpr EAutomationTestFlags WorldTestFlags = SceneGraphTestFixtures::WorldTestFlags & ~EAutomationTestFlags::ServerContext;

/** Reads the subsystem's pass bookkeeping, drives its engine end-of-frame fallback and appends test processors to its stages. */
struct FMassEndOfFrameSubsystemTestAccess
{
	static bool AreStagesBuilt(const UMassEndOfFrameSubsystem& Subsystem)
	{
		return Subsystem.bStagesBuilt;
	}

	static void CallEngineEndFrame(UMassEndOfFrameSubsystem& Subsystem)
	{
		Subsystem.OnEngineEndFrame();
	}

	static void AppendToSetupStage(UMassEndOfFrameSubsystem& Subsystem, UMassProcessor& Processor)
	{
		AppendToStage(Subsystem, Processor, Subsystem.SetupPipeline, Subsystem.SetupQueue);
	}

	static void AppendToApplyStage(UMassEndOfFrameSubsystem& Subsystem, UMassProcessor& Processor)
	{
		AppendToStage(Subsystem, Processor, Subsystem.ApplyPipeline, Subsystem.ApplyQueue);
	}

private:
	static void AppendToStage(UMassEndOfFrameSubsystem& Subsystem, UMassProcessor& Processor, FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue)
	{
		Processor.CallInitialize(&Subsystem, Subsystem.EntityManager.ToSharedRef());
		Pipeline.AppendProcessor(Processor);
		Queue.SetProcessors(Pipeline.GetProcessorsView());
	}
};

namespace SceneGraphMassEndOfFrameTests
{

/**
 * The SceneGraph Mass world plus its end-of-frame subsystem and a recording processor in the Apply stage.
 * The stages are built at PostInitialize, so the world needs no play.
 */
struct FHarness
{
	bool Initialize(FAutomationTestBase& Test, const bool bWithRecordingProcessor = true)
	{
		if (!Fixture.Initialize(Test))
		{
			return false;
		}
		Subsystem = GetWorld()->GetSubsystem<UMassEndOfFrameSubsystem>();
		if (Subsystem == nullptr)
		{
			Test.AddError(TEXT("The test world has no Mass end-of-frame subsystem"));
			return false;
		}
		if (!FMassEndOfFrameSubsystemTestAccess::AreStagesBuilt(*Subsystem))
		{
			Test.AddError(TEXT("The stages are not built after the world's PostInitialize"));
			return false;
		}
		// The first send hands the end-of-frame point from the subsystem's listener to the SceneGraph EndFrame node, with a pass from each.
		// Sent before the recorder joins, so the counted passes start after the handover.
		GetWorld()->SendAllEndOfFrameUpdates();
		if (bWithRecordingProcessor)
		{
			Recorder = NewObject<UEntityMassEndOfFrameRecordingTestProcessor>(Subsystem);
			FMassEndOfFrameSubsystemTestAccess::AppendToApplyStage(*Subsystem, *Recorder);
		}
		return true;
	}

	UWorld* GetWorld() const
	{
		return Fixture.WorldWrapper.GetTestWorld();
	}

	/** A world tick; GFrameCounter advances by hand because FTestWorldWrapper only advances it after BeginPlay. */
	bool TickNextFrame(const float DeltaTime = 0.01f)
	{
		GFrameCounter++;
		return Fixture.WorldWrapper.TickTestWorld(DeltaTime);
	}

	FSceneGraphGameWorldFixture Fixture;
	UMassEndOfFrameSubsystem* Subsystem = nullptr;
	UEntityMassEndOfFrameRecordingTestProcessor* Recorder = nullptr;
};

} // namespace SceneGraphMassEndOfFrameTests

/**
 * The engine end-of-frame fallback runs the pass of a world ticked since its last pass, and only then.
 * A tick nothing presented gets a late pass at the next tick's end, unless that tick is in the same engine frame.
 * A host without engine frames thus presents every other tick.
 * The harness calls the handler itself: no engine frame ends inside an automation step, and a broadcast would run every engine listener.
 * The harness keeps the engine's order, the tick and the end of frame under one GFrameCounter value, the bump after.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameEngineEndFrameFallbackTest, TEST_NAME_ROOT ".EngineEndFrameFallbackRunsWhenTickedSinceLastPass", WorldTestFlags)
bool FSceneGraphMassEndOfFrameEngineEndFrameFallbackTest::RunTest(const FString& Parameters)
{
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();
	UMassEndOfFrameSubsystem& Subsystem = *Harness.Subsystem;
	const int32 CountAtStart = Harness.Recorder->ExecutionCount;
	UTEST_TRUE(TEXT("The subsystem listens to the engine end of frame"), FCoreDelegates::OnEndFrame.IsBoundToObject(&Subsystem));

	FMassEndOfFrameSubsystemTestAccess::CallEngineEndFrame(Subsystem);
	UTEST_EQUAL(TEXT("A world never ticked gets no pass from the engine end of frame"), Harness.Recorder->ExecutionCount, CountAtStart);

	UTEST_TRUE(TEXT("The never-drawn world ticks"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The tick itself runs no pass"), Harness.Recorder->ExecutionCount, CountAtStart);
	FMassEndOfFrameSubsystemTestAccess::CallEngineEndFrame(Subsystem);
	UTEST_EQUAL(TEXT("The engine end of frame runs the pass of a ticked world that reached no end-of-frame point"), Harness.Recorder->ExecutionCount, CountAtStart + 1);
	FMassEndOfFrameSubsystemTestAccess::CallEngineEndFrame(Subsystem);
	UTEST_EQUAL(TEXT("A second engine end of frame in the same frame runs no pass"), Harness.Recorder->ExecutionCount, CountAtStart + 1);

	UTEST_TRUE(TEXT("The world ticks a drawn frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The end-of-frame point runs the pass"), Harness.Recorder->ExecutionCount, CountAtStart + 2);
	FMassEndOfFrameSubsystemTestAccess::CallEngineEndFrame(Subsystem);
	UTEST_EQUAL(TEXT("The engine end of frame stands down once the end-of-frame point ran the pass"), Harness.Recorder->ExecutionCount, CountAtStart + 2);

	// A host that ends no engine frame: nothing presents between the ticks.
	UTEST_TRUE(TEXT("The world ticks a frame nothing presents"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The tick end runs no pass while the previous tick was presented"), Harness.Recorder->ExecutionCount, CountAtStart + 2);
	UTEST_TRUE(TEXT("The world ticks the next frame"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The next tick's end runs the late pass of the tick nothing presented"), Harness.Recorder->ExecutionCount, CountAtStart + 3);
	UTEST_TRUE(TEXT("The world ticks again"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("A tick after a late pass runs no pass of its own"), Harness.Recorder->ExecutionCount, CountAtStart + 3);

	// A second tick in the same engine frame presents nothing mid-frame.
	// The engine end of frame presents for both.
	UTEST_TRUE(TEXT("The world ticks a second time in the frame"), Harness.Fixture.WorldWrapper.TickTestWorld(0.01f));
	UTEST_EQUAL(TEXT("A sub-tick runs no late pass"), Harness.Recorder->ExecutionCount, CountAtStart + 3);
	FMassEndOfFrameSubsystemTestAccess::CallEngineEndFrame(Subsystem);
	UTEST_EQUAL(TEXT("The engine end of frame runs the pass the two ticks are owed"), Harness.Recorder->ExecutionCount, CountAtStart + 4);

	// Without engine frames the late pass settles on every other tick.
	UTEST_TRUE(TEXT("The world ticks once more"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The tick after a presented frame runs no pass"), Harness.Recorder->ExecutionCount, CountAtStart + 4);
	UTEST_TRUE(TEXT("The world ticks a second time"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The second tick runs the late pass"), Harness.Recorder->ExecutionCount, CountAtStart + 5);
	UTEST_TRUE(TEXT("The world ticks a third time"), Harness.TickNextFrame());
	UTEST_EQUAL(TEXT("The third tick runs none"), Harness.Recorder->ExecutionCount, CountAtStart + 5);
	return true;
}

/** The pass hands out the world seconds since the previous pass, 0 for the first pass and for a repeat pass in the same frame. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameDeltaTimeTest, TEST_NAME_ROOT ".DeltaTimeIsWorldTimeSinceThePreviousPass", WorldTestFlags)
bool FSceneGraphMassEndOfFrameDeltaTimeTest::RunTest(const FString& Parameters)
{
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();
	const float Tolerance = 1.e-4f;

	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The first recorded pass runs"), Harness.Recorder->ExecutionCount, 1);
	UTEST_EQUAL_TOLERANCE(TEXT("A pass with no tick since the previous one hands out a zero DeltaTime"), Harness.Recorder->LastDeltaTime, 0.f, Tolerance);

	// No engine end of frame runs in the harness, so the only pass of this frame is the end-of-frame one.
	UTEST_TRUE(TEXT("The world ticks a quarter second"), Harness.TickNextFrame(0.25f));
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The second pass runs"), Harness.Recorder->ExecutionCount, 2);
	UTEST_EQUAL_TOLERANCE(TEXT("The second pass hands out the world seconds since the first"), Harness.Recorder->LastDeltaTime, 0.25f, Tolerance);

	UTEST_TRUE(TEXT("A repeat pass runs in the same frame"), Harness.Subsystem->SendEndOfFrameUpdates());
	UTEST_EQUAL(TEXT("The repeat pass runs the processors"), Harness.Recorder->ExecutionCount, 3);
	UTEST_EQUAL_TOLERANCE(TEXT("The repeat pass hands out a zero DeltaTime"), Harness.Recorder->LastDeltaTime, 0.f, Tolerance);

	UTEST_TRUE(TEXT("The world ticks three tenths of a second"), Harness.TickNextFrame(0.3f));
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The pass after the repeat runs"), Harness.Recorder->ExecutionCount, 4);
	UTEST_EQUAL_TOLERANCE(TEXT("The repeat pass did not move the DeltaTime base"), Harness.Recorder->LastDeltaTime, 0.3f, Tolerance);
	return true;
}

/** The pass is skipped inside a world tick and while Mass is processing, and runs again once both are over. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameSkipGuardsTest, TEST_NAME_ROOT ".PassSkippedInsideTickAndProcessing", WorldTestFlags)
bool FSceneGraphMassEndOfFrameSkipGuardsTest::RunTest(const FString& Parameters)
{
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();

	World->bInTick = true;
	const bool bRanInsideTick = Harness.Subsystem->SendEndOfFrameUpdates();
	World->bInTick = false;
	UTEST_FALSE(TEXT("The pass is skipped inside a world tick"), bRanInsideTick);
	UTEST_EQUAL(TEXT("The processors did not run inside the tick"), Harness.Recorder->ExecutionCount, 0);

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = Harness.Fixture.EntityManager->NewProcessingScope();
		UTEST_FALSE(TEXT("The pass is skipped while Mass is processing"), Harness.Subsystem->SendEndOfFrameUpdates());
		UTEST_EQUAL(TEXT("The processors did not run while Mass was processing"), Harness.Recorder->ExecutionCount, 0);
	}

	UTEST_TRUE(TEXT("The pass runs once the guards lift"), Harness.Subsystem->SendEndOfFrameUpdates());
	UTEST_EQUAL(TEXT("The processors ran once the guards lifted"), Harness.Recorder->ExecutionCount, 1);
	return true;
}

/**
 * A stage whose processors have no work is skipped.
 * The query processor owns a query no entity matches, and its stage holds nothing else to do once the world's first pass drained the signals.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameStageWorkTest, TEST_NAME_ROOT ".StageWithoutWorkIsSkipped", WorldTestFlags)
bool FSceneGraphMassEndOfFrameStageWorkTest::RunTest(const FString& Parameters)
{
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this, /*bWithRecordingProcessor*/ false))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();
	FMassEntityManager& EntityManager = *Harness.Fixture.EntityManager;

	UEntityMassEndOfFrameQueryTestProcessor* QueryProcessor = NewObject<UEntityMassEndOfFrameQueryTestProcessor>(Harness.Subsystem);
	FMassEndOfFrameSubsystemTestAccess::AppendToApplyStage(*Harness.Subsystem, *QueryProcessor);

	// The first frames drain the signals the fixture's entity creation raised, which give the Apply stage work whether or not its queries match.
	for (int32 DrainFrame = 0; DrainFrame < 2; ++DrainFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a drain frame"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	const int32 CountAfterDrain = QueryProcessor->ExecutionCount;

	UTEST_TRUE(TEXT("The world ticks a frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Apply stage is skipped while no processor has work"), QueryProcessor->ExecutionCount, CountAfterDrain);

	const FMassArchetypeHandle Archetype = EntityManager.CreateArchetype({FEntityMassEndOfFrameTestFragment::StaticStruct()});
	const FMassEntityHandle Entity = EntityManager.CreateEntity(Archetype);
	UTEST_TRUE(TEXT("The matching entity exists"), EntityManager.IsEntityValid(Entity));

	UTEST_TRUE(TEXT("The world ticks another frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Apply stage runs once an archetype matches the query"), QueryProcessor->ExecutionCount, CountAfterDrain + 1);

	EntityManager.DestroyEntity(Entity);
	return true;
}

/**
 * The Setup stage is skipped once none of its processors has work, and runs whole once one has.
 * The transform publication processor answers for the world's transform queue, empty once the fixture's entities published.
 * The recorder joins Setup with no work of its own.
 * A transform queued after the tick runs the stage with the recorder in it, then the recorder claims work of its own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameSetupStageWorkTest, TEST_NAME_ROOT ".SetupStageWithoutWorkIsSkipped", WorldTestFlags)
bool FSceneGraphMassEndOfFrameSetupStageWorkTest::RunTest(const FString& Parameters)
{
	// The queued publication the test waits on is the deferred path, not the inline rollback.
	const FScopedBoolCVar DeferPublication{TEXT("SceneGraph.Mass.DeferTransformPublication"), true};
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this, /*bWithRecordingProcessor*/ false))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();

	UEntityMassEndOfFrameRecordingTestProcessor* Recorder = NewObject<UEntityMassEndOfFrameRecordingTestProcessor>(Harness.Subsystem);
	Recorder->bHasPendingWork = false;
	FMassEndOfFrameSubsystemTestAccess::AppendToSetupStage(*Harness.Subsystem, *Recorder);

	verse::entity* Child = nullptr;
	verse::transform_component* TransformComponent = Harness.Fixture.CreateDetachedChildWith<verse::transform_component>(*this, Child);
	UTEST_NOT_NULL(TEXT("The child carries a transform component"), TransformComponent);
	UTEST_TRUE(TEXT("The child joins the scene"), Harness.Fixture.RootEntity->AddEntitiesNative({ Child }));

	// The first frames publish the transforms the entity creations queued.
	for (int32 DrainFrame = 0; DrainFrame < 2; ++DrainFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a drain frame"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	const int32 CountAfterDrain = Recorder->ExecutionCount;

	UTEST_TRUE(TEXT("The world ticks a frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Setup stage is skipped while no processor has work"), Recorder->ExecutionCount, CountAfterDrain);

	// A transform queued after the tick is the publication processor's work.
	// The stage runs whole, the recorder with it.
	FTransform Moved = TransformComponent->GetGlobalFTransform();
	Moved.AddToTranslation(FVector(10.0, 0.0, 0.0));
	UE::SceneGraphAPI::SetGlobalTransformOnComponent(TransformComponent, Moved, ETransformElements::Translation);
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("A queued transform publication runs the Setup stage"), Recorder->ExecutionCount, CountAfterDrain + 1);

	Recorder->bHasPendingWork = true;
	UTEST_TRUE(TEXT("The world ticks another frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Setup stage runs once a processor has work"), Recorder->ExecutionCount, CountAfterDrain + 2);
	return true;
}

/**
 * An entity presented away from where it is simulated is asked about on every pass, so the Setup stage runs while one carries a render offset.
 * The stage is skipped again once that entity left the scene.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameCarriedRenderOffsetTest, TEST_NAME_ROOT ".SetupStageRunsWhileRenderOffsetIsCarried", WorldTestFlags)
bool FSceneGraphMassEndOfFrameCarriedRenderOffsetTest::RunTest(const FString& Parameters)
{
	const FScopedBoolCVar DeferPublication{TEXT("SceneGraph.Mass.DeferTransformPublication"), true};
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this, /*bWithRecordingProcessor*/ false))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();

	UEntityMassEndOfFrameRecordingTestProcessor* Recorder = NewObject<UEntityMassEndOfFrameRecordingTestProcessor>(Harness.Subsystem);
	Recorder->bHasPendingWork = false;
	FMassEndOfFrameSubsystemTestAccess::AppendToSetupStage(*Harness.Subsystem, *Recorder);

	verse::entity* Child = nullptr;
	verse::transform_component* TransformComponent = Harness.Fixture.CreateDetachedChildWith<verse::transform_component>(*this, Child);
	UTEST_NOT_NULL(TEXT("The child carries a transform component"), TransformComponent);
	UTEST_TRUE(TEXT("The child joins the scene"), Harness.Fixture.RootEntity->AddEntitiesNative({ Child }));

	// The first frames publish the transforms the entity creations queued.
	for (int32 DrainFrame = 0; DrainFrame < 2; ++DrainFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a drain frame"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	const int32 CountAfterDrain = Recorder->ExecutionCount;

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*World);
	UTEST_TRUE(TEXT("The world ticks a frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Setup stage is skipped while the handler presents nothing away"), Recorder->ExecutionCount, CountAfterDrain);

	// The render signal brings the pass that stages the offset.
	// The frames after it have nothing queued.
	Handler.Drawn = TransformComponent;
	Handler.Simulated = TransformComponent->GetGlobalFTransform();
	Handler.Offset = FVector(0.0, 0.0, 50.0);
	TransformComponent->SignalRenderTransformChanged();
	constexpr int32 NumCarriedFrames = 3;
	for (int32 CarriedFrame = 0; CarriedFrame < NumCarriedFrames; ++CarriedFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a frame with the offset carried"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	UTEST_EQUAL(TEXT("The Setup stage runs on every pass while an offset is carried"), Recorder->ExecutionCount, CountAfterDrain + NumCarriedFrames);

	// The pass that follows the removal finds no entity left to ask about.
	UTEST_TRUE(TEXT("The child leaves the scene"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("The world ticks the frame of the removal"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	const int32 CountAfterRemoval = Recorder->ExecutionCount;
	for (int32 IdleFrame = 0; IdleFrame < 2; ++IdleFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a frame with no offset left"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	UTEST_EQUAL(TEXT("The Setup stage is skipped again once the entity that carried the offset is gone"), Recorder->ExecutionCount, CountAfterRemoval);
	return true;
}

/**
 * Commands deferred since the previous pass land even when no stage has work.
 * A SceneGraph entity removal in a paused world queues its DestroyEntity through the manager's deferred buffer, and no processing phase runs there to flush it.
 * Two recorders with no work of their own prove that both stages were skipped.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFramePendingCommandsTest, TEST_NAME_ROOT ".PendingCommandsFlushWithoutStageWork", WorldTestFlags)
bool FSceneGraphMassEndOfFramePendingCommandsTest::RunTest(const FString& Parameters)
{
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this, /*bWithRecordingProcessor*/ false))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();
	FMassEntityManager& EntityManager = *Harness.Fixture.EntityManager;

	UEntityMassEndOfFrameRecordingTestProcessor* SetupRecorder = NewObject<UEntityMassEndOfFrameRecordingTestProcessor>(Harness.Subsystem);
	UEntityMassEndOfFrameRecordingTestProcessor* ApplyRecorder = NewObject<UEntityMassEndOfFrameRecordingTestProcessor>(Harness.Subsystem);
	SetupRecorder->bHasPendingWork = false;
	ApplyRecorder->bHasPendingWork = false;
	FMassEndOfFrameSubsystemTestAccess::AppendToSetupStage(*Harness.Subsystem, *SetupRecorder);
	FMassEndOfFrameSubsystemTestAccess::AppendToApplyStage(*Harness.Subsystem, *ApplyRecorder);

	// The first frames publish the transforms and drain the signals the fixture's entity creation raised.
	for (int32 DrainFrame = 0; DrainFrame < 2; ++DrainFrame)
	{
		UTEST_TRUE(TEXT("The world ticks a drain frame"), Harness.TickNextFrame());
		World->SendAllEndOfFrameUpdates();
	}
	const int32 SetupCountAfterDrain = SetupRecorder->ExecutionCount;
	const int32 ApplyCountAfterDrain = ApplyRecorder->ExecutionCount;

	const FMassArchetypeHandle Archetype = EntityManager.CreateArchetype({FEntityMassEndOfFrameTestFragment::StaticStruct()});
	const FMassEntityHandle Entity = EntityManager.CreateEntity(Archetype);
	EntityManager.Defer().DestroyEntity(Entity);
	UTEST_TRUE(TEXT("The deferred destroy waits for a flush"), EntityManager.IsEntityValid(Entity));

	UTEST_TRUE(TEXT("The world ticks a frame"), Harness.TickNextFrame());
	World->SendAllEndOfFrameUpdates();
	UTEST_EQUAL(TEXT("The Setup stage was skipped"), SetupRecorder->ExecutionCount, SetupCountAfterDrain);
	UTEST_EQUAL(TEXT("The Apply stage was skipped"), ApplyRecorder->ExecutionCount, ApplyCountAfterDrain);
	UTEST_FALSE(TEXT("The pass flushed the deferred destroy with no stage work"), EntityManager.IsEntityValid(Entity));
	return true;
}

/**
 * One send publishes the child of a parent moved since the previous send.
 * The child follows its parent in the transform computation, which the send has to run before the pass reads the transform queue.
 * A world drawn without a tick in between, a paused game or a thumbnail scene, gets no later publication to repair a late child.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEndOfFrameMovedParentTest, TEST_NAME_ROOT ".PublishesChildOfMovedParent", WorldTestFlags)
bool FSceneGraphMassEndOfFrameMovedParentTest::RunTest(const FString& Parameters)
{
	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FScopedBoolCVar DeferTransformPublication{TEXT("SceneGraph.Mass.DeferTransformPublication"), true};
	SceneGraphMassEndOfFrameTests::FHarness Harness;
	if (!Harness.Initialize(*this, /*bWithRecordingProcessor*/ false))
	{
		return false;
	}
	UWorld* World = Harness.GetWorld();
	FSceneGraphGameWorldFixture& Fixture = Harness.Fixture;

	verse::entity* Parent = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!Parent || !MeshComponent)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Parenting the mesh entity succeeds"), Parent->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("Adding the parent to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Parent }));
	verse::transform_component* ParentTransform = Parent->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The parent has a transform component"), ParentTransform);

	// A send and the engine's begin-frame step, so the move below happens in a world whose entities are already presented.
	World->SendAllEndOfFrameUpdates();
	FExecutionManager::Get().Execute(0.01f);

	const FTransform MovedTransform(FVector(100.0, 200.0, 300.0));
	ParentTransform->SetGlobalFTransform(MovedTransform);
	World->SendAllEndOfFrameUpdates();

	const FMassEntityView ChildView = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The child has a Mass entity"), ChildView.IsValid());
	const FTransformFragment* TransformFragment = ChildView.GetFragmentDataPtr<FTransformFragment>();
	UTEST_NOT_NULL(TEXT("The child has a transform fragment"), TransformFragment);
	const bool bPublished = TransformFragment->GetTransform().GetLocation().Equals(MovedTransform.GetLocation());
	TestTrue(TEXT("The send that follows the parent's move publishes the child's transform"), bPublished);

	UTEST_TRUE(TEXT("Removing the parent from the scene succeeds"), Parent->RemoveFromParentNative());
	return bPublished;
}

#undef TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
