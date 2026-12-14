// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#define TEST_NAME_ROOT "System.Engine.Mass.MassEngine.Physics.Stress"

// Volume pass over the Mass physics body initialization (StressFilter, left out of the default filter). The transform stress
// exerciser spawns N collidable cube entities under the root simulation entity, the batcher and the initializer run as they do
// in a frame, the world ticks with the entities orbiting, the entities leave; repeated, then twice more with the entities leaving
// while their request is still in flight. Run with "Automation SetFilter Stress; RunTests System.Engine.Mass.MassEngine.Physics.Stress".
// -MassPhysicsStress.Count=, -MassPhysicsStress.Cycles= and -MassPhysicsStress.Ticks= override the volume. With
// p.Chaos.EnableAsyncInitBody on, or -MassPhysicsStress.DirectPath, the rigid bodies take the direct path: the cycles then
// check that Mass holds no body, and the timings compare the two paths. -MassPhysicsStress.Simulate makes the test world step
// its physics solver each tick (a test world does not by default), so one solver step per tick and the solver's particle count
// are checked as well.

#include "Chaos/PBDRigidsSOAs.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Processor.h"
#include "Mass/TestableEnsures.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/StringOutputDevice.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "PhysicsEngine/BodyInstance.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "Templates/SharedPointer.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"

// BH-RULE: One exerciser run per process by design; the fixed-step and frame-counter cases assume default physics settings.

namespace MassPhysicsBodyInstancesStressTests
{

using SceneGraphTestFixtures::CreateProcessorByPath;
using SceneGraphTestFixtures::FScopedBoolCVar;
using SceneGraphTestFixtures::FSceneGraphMassTestFixture;
using SceneGraphTestFixtures::RunProcessor;

constexpr EAutomationTestFlags StressTestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::StressFilter;

static const TCHAR* BatcherClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatcher");
static const TCHAR* BatchInitializerClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatchInitializer");
static const TCHAR* StartCommandName = TEXT("SceneGraph.Mass.Test.TransformStress.Start");
static const TCHAR* StopCommandName = TEXT("SceneGraph.Mass.Test.TransformStress.Stop");

constexpr int32 DefaultEntityCount = 10000;
constexpr int32 DefaultCycles = 3;
constexpr int32 DefaultTicksPerCycle = 10;

/** What the world holds between cycles. Equal before and after a cycle means nothing leaked. */
struct FWorldCounts
{
	int32 BodyEntities = 0;
	int32 BodiesWithActor = 0;
	int32 Requests = 0;
	int32 SolverParticles = 0;
	int32 SolverStatic = 0;
	int32 SolverKinematic = 0;
	int32 SolverDynamic = 0;
	int32 SolverFrame = 0;
	int32 Objects = 0;
	uint64 UsedPhysicalBytes = 0;

	FString ToString() const
	{
		return FString::Printf(TEXT("%d body entities (%d with a physics actor), %d requests, %d solver particles (%d static, %d kinematic, %d dynamic) at solver frame %d, %d objects, %.1f MB"),
			BodyEntities, BodiesWithActor, Requests, SolverParticles, SolverStatic, SolverKinematic, SolverDynamic, SolverFrame, Objects, UsedPhysicalBytes / (1024.0 * 1024.0));
	}
};

static FWorldCounts CountWorld(FSceneGraphMassTestFixture& Fixture)
{
	FWorldCounts Counts;
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	FMassEntityQuery BodyQuery(EntityManager.AsShared());
	BodyQuery.AddRequirement<FMassPhysicsBodyInstanceFragment>(EMassFragmentAccess::ReadOnly);
	FMassExecutionContext ExecutionContext(EntityManager);
	BodyQuery.ForEachEntityChunk(ExecutionContext, [&Counts](FMassExecutionContext& ChunkContext)
		{
			for (const FMassPhysicsBodyInstanceFragment& Fragment : ChunkContext.GetFragmentView<FMassPhysicsBodyInstanceFragment>())
			{
				++Counts.BodyEntities;
				Counts.BodiesWithActor += (Fragment.BodyInstance.IsValid() && Fragment.BodyInstance->GetPhysicsActor() != nullptr) ? 1 : 0;
			}
		});

	FMassEntityQuery RequestQuery(EntityManager.AsShared());
	RequestQuery.AddRequirement<FMassPhysicsBodyInstancesInitializationRequestFragment>(EMassFragmentAccess::ReadOnly);
	Counts.Requests = RequestQuery.GetNumMatchingEntities();

	// The physics thread's count: it follows the game thread's bodies one step later, and only when the solver steps. The kinds
	// tell the paths apart: the Mass initializer creates a strictly static body as a static particle, the direct path as a kinematic one.
	if (FPhysScene* PhysScene = Fixture.WorldWrapper.GetTestWorld()->GetPhysicsScene())
	{
		if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
		{
			const Chaos::FPBDRigidsSOAs& Particles = Solver->GetParticles();
			Counts.SolverParticles = Particles.GetAllParticlesView().Num();
			for (const Chaos::FTransientGeometryParticleHandle& Particle : Particles.GetAllParticlesView())
			{
				const Chaos::EObjectStateType State = Particle.ObjectState();
				Counts.SolverStatic += State == Chaos::EObjectStateType::Static ? 1 : 0;
				Counts.SolverKinematic += State == Chaos::EObjectStateType::Kinematic ? 1 : 0;
				Counts.SolverDynamic += (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping) ? 1 : 0;
			}
			Counts.SolverFrame = Solver->GetCurrentFrame();
		}
	}
	Counts.Objects = GUObjectArray.GetObjectArrayNumMinusAvailable();
	Counts.UsedPhysicalBytes = FPlatformMemory::GetStats().UsedPhysical;
	return Counts;
}

/** One world tick; with bSimulate the physics solver steps as well, as the world's physics tick functions do in a frame. */
static void TickWorld(FSceneGraphMassTestFixture& Fixture, const bool bSimulate)
{
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	if (bSimulate)
	{
		UWorld& World = *Fixture.WorldWrapper.GetTestWorld();
		FPhysScene* PhysScene = World.GetPhysicsScene();
		Chaos::FPhysicsSolver* Solver = PhysScene != nullptr ? PhysScene->GetSolver() : nullptr;
		// A fixed-step solver (bTickPhysicsAsync) steps once per whole step of accumulated time, so each tick hands it one step,
		// or the default step where the solver reports none.
		const float AsyncDeltaTime = (Solver != nullptr && Solver->IsUsingFixedDt()) ? static_cast<float>(Solver->GetAsyncDeltaTime()) : 0.0f;
		const float PhysicsDeltaTime = AsyncDeltaTime > 0.0f ? AsyncDeltaTime : 0.01f;
		World.SetupPhysicsTickFunctions(PhysicsDeltaTime);
		World.StartPhysicsSim();
		// FinishPhysicsSim asserts that the solver task completed; the end-physics tick function waits for it the same way.
		if (Solver != nullptr)
		{
			Solver->WaitOnPendingTasks_External();
		}
		World.FinishPhysicsSim();
	}
}

/** The body instances of every body entity. Held past the entities, they tell whether each body's physics actor was terminated. */
static TArray<TSharedPtr<FBodyInstance>> CollectBodies(FSceneGraphMassTestFixture& Fixture)
{
	TArray<TSharedPtr<FBodyInstance>> Bodies;
	FMassEntityQuery BodyQuery(Fixture.EntityManager->AsShared());
	BodyQuery.AddRequirement<FMassPhysicsBodyInstanceFragment>(EMassFragmentAccess::ReadOnly);
	FMassExecutionContext ExecutionContext(*Fixture.EntityManager);
	BodyQuery.ForEachEntityChunk(ExecutionContext, [&Bodies](FMassExecutionContext& ChunkContext)
		{
			for (const FMassPhysicsBodyInstanceFragment& Fragment : ChunkContext.GetFragmentView<FMassPhysicsBodyInstanceFragment>())
			{
				Bodies.Add(Fragment.BodyInstance);
			}
		});
	return Bodies;
}

static int32 CountBodiesWithActor(const TArray<TSharedPtr<FBodyInstance>>& Bodies)
{
	int32 Count = 0;
	for (const TSharedPtr<FBodyInstance>& Body : Bodies)
	{
		Count += (Body.IsValid() && Body->GetPhysicsActor() != nullptr) ? 1 : 0;
	}
	return Count;
}

/** Runs a console command against the test world. The command's output comes back as text; false (after reporting) when the command does not exist. */
static bool RunConsoleCommand(FAutomationTestBase& Test, const TCHAR* CommandName, const TArray<FString>& Args, UWorld& World, FString& OutOutput)
{
	IConsoleObject* ConsoleObject = IConsoleManager::Get().FindConsoleObject(CommandName);
	IConsoleCommand* Command = ConsoleObject != nullptr ? ConsoleObject->AsCommand() : nullptr;
	if (Command == nullptr)
	{
		Test.AddError(FString::Printf(TEXT("Console command %s was not found"), CommandName));
		return false;
	}
	FStringOutputDevice Output;
	Command->Execute(Args, &World, Output);
	OutOutput = Output.TrimEnd();
	return true;
}

/** A frame after a removal, then a collection, so the counts compare with the baseline. */
static void SettleWorld(FSceneGraphMassTestFixture& Fixture, TNotNull<UMassProcessor*> Batcher, TNotNull<UMassProcessor*> BatchInitializer, const bool bSimulate)
{
	TickWorld(Fixture, bSimulate);
	RunProcessor(Fixture, Batcher);
	RunProcessor(Fixture, BatchInitializer);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}

} // namespace MassPhysicsBodyInstancesStressTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsTransformStressCyclesTest, TEST_NAME_ROOT ".TransformStressCycles", MassPhysicsBodyInstancesStressTests::StressTestFlags)
bool FMassPhysicsTransformStressCyclesTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesStressTests;

	int32 EntityCount = DefaultEntityCount;
	int32 Cycles = DefaultCycles;
	int32 TicksPerCycle = DefaultTicksPerCycle;
	FParse::Value(FCommandLine::Get(), TEXT("MassPhysicsStress.Count="), EntityCount);
	FParse::Value(FCommandLine::Get(), TEXT("MassPhysicsStress.Cycles="), Cycles);
	FParse::Value(FCommandLine::Get(), TEXT("MassPhysicsStress.Ticks="), TicksPerCycle);
	EntityCount = FMath::Clamp(EntityCount, 1, 200000);
	Cycles = FMath::Max(Cycles, 1);
	TicksPerCycle = FMath::Max(TicksPerCycle, 1);
	const bool bDirectPath = FParse::Param(FCommandLine::Get(), TEXT("MassPhysicsStress.DirectPath"));
	const bool bSimulate = FParse::Param(FCommandLine::Get(), TEXT("MassPhysicsStress.Simulate"));

	const UE::Mass::Test::FInProgressTestScope TestScope;
	// Both on, as the exerciser expects: the Mass mesh implementation gives the entities a static mesh fragment, the batcher their bodies.
	const FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	const FScopedBoolCVar EnableMassBodyInitialization{UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, !bDirectPath};
	FSceneGraphMassTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld& World = *Fixture.WorldWrapper.GetTestWorld();
#if WITH_EDITOR
	// UWorld::CreateWorld registers the physics tick functions for trace collision in editor builds; TickWorld steps the solver itself.
	World.bEnableTraceCollision = false;
#endif
	UMassProcessor* Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, &World);
	if (Batcher == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}
	// SettleWorld collects garbage, and nothing but this test holds the processors.
	const TStrongObjectPtr<UMassProcessor> KeepBatcher(Batcher);
	const TStrongObjectPtr<UMassProcessor> KeepBatchInitializer(BatchInitializer);

	const TArray<FString> StartArgs = {FString::FromInt(EntityCount)};
	const TArray<FString> NoArgs;
	FString Output;

	// One empty frame first, so the baseline holds whatever the world creates on its own.
	SettleWorld(Fixture, Batcher, BatchInitializer, bSimulate);
	const FWorldCounts Baseline = CountWorld(Fixture);
	const bool bMassPath = !bDirectPath && !FPhysScene::SupportsAsyncPhysicsStateCreation();
	const Chaos::FPhysicsSolver* Solver = World.GetPhysicsScene() != nullptr ? World.GetPhysicsScene()->GetSolver() : nullptr;
	const FString SolverStep = Solver == nullptr ? FString(TEXT("no solver")) : Solver->IsUsingFixedDt() ? FString::Printf(TEXT("fixed step %.6f s"), Solver->GetAsyncDeltaTime()) : FString(TEXT("variable step"));
	AddInfo(FString::Printf(TEXT("%d entities, %d cycles, %d ticks per cycle, %s path, async physics state creation %s, solver stepping %s (%s). Baseline: %s")
		, EntityCount, Cycles, TicksPerCycle, bMassPath ? TEXT("Mass") : TEXT("direct"), FPhysScene::SupportsAsyncPhysicsStateCreation() ? TEXT("on") : TEXT("off")
		, bSimulate ? TEXT("on") : TEXT("off"), *SolverStep, *Baseline.ToString()));

	for (int32 Cycle = 0; Cycle < Cycles; ++Cycle)
	{
		double Time = FPlatformTime::Seconds();
		if (!RunConsoleCommand(*this, StartCommandName, StartArgs, World, Output))
		{
			return false;
		}
		const double StartSeconds = FPlatformTime::Seconds() - Time;
		UTEST_TRUE(FString::Printf(TEXT("Cycle %d: the exerciser started: %s"), Cycle, *Output), Output.Contains(TEXT("stress started")));
		UTEST_FALSE(FString::Printf(TEXT("Cycle %d: the exerciser loaded its mesh: %s"), Cycle, *Output), Output.Contains(TEXT("failed to load")));

		Time = FPlatformTime::Seconds();
		RunProcessor(Fixture, Batcher);
		const double BatchSeconds = FPlatformTime::Seconds() - Time;
		const FWorldCounts Requested = CountWorld(Fixture);
		if (bMassPath)
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: every entity has a body to initialize"), Cycle), Requested.BodyEntities - Baseline.BodyEntities, EntityCount);
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: one mesh, collision setting and body type make one request, so one init helper and one physics write lock"), Cycle), Requested.Requests, 1);
		}
		else
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: the direct path creates the bodies, Mass holds none"), Cycle), Requested.BodyEntities, Baseline.BodyEntities);
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: on the direct path nothing is requested"), Cycle), Requested.Requests, 0);
		}

		Time = FPlatformTime::Seconds();
		RunProcessor(Fixture, BatchInitializer);
		const double InitializeSeconds = FPlatformTime::Seconds() - Time;
		const FWorldCounts Initialized = CountWorld(Fixture);
		if (bMassPath)
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: every body has a physics actor"), Cycle), Initialized.BodiesWithActor - Baseline.BodiesWithActor, EntityCount);
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: the request is consumed"), Cycle), Initialized.Requests, 0);
		}
		TArray<TSharedPtr<FBodyInstance>> Bodies = CollectBodies(Fixture);

		Time = FPlatformTime::Seconds();
		for (int32 Tick = 0; Tick < TicksPerCycle; ++Tick)
		{
			TickWorld(Fixture, bSimulate);
		}
		const double TickSeconds = (FPlatformTime::Seconds() - Time) / FMath::Max(1, TicksPerCycle);
		const FWorldCounts Ticked = CountWorld(Fixture);
		if (bSimulate)
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: the solver stepped once per tick"), Cycle), Ticked.SolverFrame - Initialized.SolverFrame, TicksPerCycle);
		}

		Time = FPlatformTime::Seconds();
		if (!RunConsoleCommand(*this, StopCommandName, NoArgs, World, Output))
		{
			return false;
		}
		const double StopSeconds = FPlatformTime::Seconds() - Time;
		UTEST_TRUE(FString::Printf(TEXT("Cycle %d: the exerciser removed every entity: %s"), Cycle, *Output), Output.Contains(TEXT("stress stopped, removed")) && !Output.Contains(TEXT("failed to detach")));
		if (bSimulate)
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: the solver stepped and holds every body"), Cycle), Ticked.SolverParticles - Baseline.SolverParticles, EntityCount);
		}

		SettleWorld(Fixture, Batcher, BatchInitializer, bSimulate);
		const int32 ActorsLeft = CountBodiesWithActor(Bodies);
		Bodies.Reset();
		const FWorldCounts After = CountWorld(Fixture);
		AddInfo(FString::Printf(TEXT("Cycle %d: start %.3f s, batch %.3f s, initialize %.3f s, tick %.4f s (mean of %d), stop %.3f s. Live: %s. After: %s")
			, Cycle, StartSeconds, BatchSeconds, InitializeSeconds, TickSeconds, TicksPerCycle, StopSeconds, *Ticked.ToString(), *After.ToString()));
		UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: no body entity leaks"), Cycle), After.BodyEntities, Baseline.BodyEntities);
		UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: every body's physics actor is terminated"), Cycle), ActorsLeft, 0);
		if (bSimulate)
		{
			UTEST_EQUAL(FString::Printf(TEXT("Cycle %d: the solver is back to its particle count"), Cycle), After.SolverParticles, Baseline.SolverParticles);
		}
	}

	if (!bMassPath)
	{
		AddInfo(TEXT("The Mass path is not taken, so the churn cases do not apply"));
		return true;
	}

	// The entities leave while their request is in flight. Same frame: the bodies the initializer makes have no scene to join, so the
	// rigid bodies terminate them. A frame and a collection later: the owners are gone, so the initializer skips or terminates them itself.
	for (const bool bFrameBeforeInitialize : {false, true})
	{
		const TCHAR* Churn = bFrameBeforeInitialize ? TEXT("Churn across frames") : TEXT("Churn in one frame");
		if (!RunConsoleCommand(*this, StartCommandName, StartArgs, World, Output))
		{
			return false;
		}
		UTEST_TRUE(FString::Printf(TEXT("%s: the exerciser started: %s"), Churn, *Output), Output.Contains(TEXT("stress started")));
		UTEST_FALSE(FString::Printf(TEXT("%s: the exerciser loaded its mesh: %s"), Churn, *Output), Output.Contains(TEXT("failed to load")));
		RunProcessor(Fixture, Batcher);
		UTEST_EQUAL(FString::Printf(TEXT("%s: the request is in flight"), Churn), CountWorld(Fixture).Requests, 1);
		TArray<TSharedPtr<FBodyInstance>> Bodies = CollectBodies(Fixture);
		UTEST_EQUAL(FString::Printf(TEXT("%s: every entity has a body in the request"), Churn), Bodies.Num() - Baseline.BodyEntities, EntityCount);
		if (!RunConsoleCommand(*this, StopCommandName, NoArgs, World, Output))
		{
			return false;
		}
		UTEST_TRUE(FString::Printf(TEXT("%s: the exerciser removed every entity: %s"), Churn, *Output), Output.Contains(TEXT("stress stopped, removed")) && !Output.Contains(TEXT("failed to detach")));
		if (bFrameBeforeInitialize)
		{
			TickWorld(Fixture, bSimulate);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}
		UTEST_EQUAL(FString::Printf(TEXT("%s: the request is still in flight"), Churn), CountWorld(Fixture).Requests, 1);

		const double Time = FPlatformTime::Seconds();
		RunProcessor(Fixture, BatchInitializer);
		const double InitializeSeconds = FPlatformTime::Seconds() - Time;
		const int32 ActorsLeft = CountBodiesWithActor(Bodies);
		Bodies.Reset();
		SettleWorld(Fixture, Batcher, BatchInitializer, bSimulate);
		const FWorldCounts After = CountWorld(Fixture);
		AddInfo(FString::Printf(TEXT("%s: initialize %.3f s for %d bodies whose entities left. After: %s"), Churn, InitializeSeconds, EntityCount, *After.ToString()));
		UTEST_EQUAL(FString::Printf(TEXT("%s: no body of the request keeps a physics actor"), Churn), ActorsLeft, 0);
		UTEST_EQUAL(FString::Printf(TEXT("%s: no body entity leaks"), Churn), After.BodyEntities, Baseline.BodyEntities);
		UTEST_EQUAL(FString::Printf(TEXT("%s: the request is consumed"), Churn), After.Requests, 0);
		if (bSimulate)
		{
			UTEST_EQUAL(FString::Printf(TEXT("%s: the solver is back to its particle count"), Churn), After.SolverParticles, Baseline.SolverParticles);
		}
	}

	return true;
}

#undef TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
