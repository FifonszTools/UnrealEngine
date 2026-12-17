// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassProcessingQueueModel.inl"

#include "Async/Fundamental/Scheduler.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"

#if WITH_MASSENTITY_DEBUG

namespace UE::Mass::LLT::ProcessingQueueModel
{

using namespace UE::Mass::ModelTests::ProcessingQueueModel;

struct FSuite
{
	using FProcessorBase = UMassLLTProcessorBase;
	using FOneQueryProcessor = UMassLLTProcessor_A;
	using FTwoQueryProcessor = UMassLLTProcessor_TwoQueries;
	using FSubsystems = std::tuple<UMassLLTWorldSubsystem, UMassLLTEngineSubsystem>;
};

TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::Model", "[Mass][ProcessingQueue][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FProcessingQueueRunResult Result = RunDriver<FSuite>(EntityManager, Seed, EProcessingQueueModelVariant::Reference);

		{
			INFO(*FString::Printf(TEXT("The processing queue agrees with the model (%s)"), *Result.Mismatch));
			CHECK(Result.Mismatch.IsEmpty());
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// a run that stopped early says nothing about what the whole sequence reaches
			continue;
		}

		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			INFO(*FString::Printf(TEXT("Seed %d makes a comparison that a model %s gets wrong"), Seed, Variant.Description));
			CHECK(Result.Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
		}
		for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
		{
			INFO(*FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description));
			CHECK(Check.IsReached(Result));
		}
	}

	{
		INFO("SingleSeedToRun is a local debugging aid and is submitted as 0");
		CHECK(SingleSeedToRun == 0);
	}
}

// The driver has to be able to tell a wrong implementation from a right one.
// The processing queue is the same in every run here, the model is not: each known-bad variant must be reported,
// by a comparison its ExpectedMismatch names.
// That every seed reaches what a variant gets wrong is asserted by Mass::ProcessingQueue::Model, not here.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelKnownBadControl", "[Mass][ProcessingQueue][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FProcessingQueueRunResult Result = RunDriver<FSuite>(EntityManager, Seed, Variant.Variant);
			INFO(*FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description, Variant.ExpectedMismatch, Seed
				, *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

// The comparisons of an execution that depend on the schedule of a real queue have to report what they are there for.
// The executions here are written by hand: each control must be reported by the comparison its ExpectedMismatch names, or pass if it has none.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelExecutionCheckControl", "[Mass][ProcessingQueue][Model]")
{
	for (const FExecutionCheckControl& Control : ExecutionCheckControls)
	{
		const FString Mismatch = RunExecutionCheckControl(EntityManager, Control.Control);
		INFO(*FString::Printf(TEXT("An execution %s is reported as '%s' (got: %s)"), Control.Description
			, Control.ExpectedMismatch ? Control.ExpectedMismatch : TEXT(""), *Mismatch));
		CHECK((Control.ExpectedMismatch ? Mismatch.Contains(Control.ExpectedMismatch) : Mismatch.IsEmpty()));
	}
}

#if MASS_DO_PARALLEL

/** Skips the calling test case when the scheduler has no task workers. */
static void SkipWithoutTaskWorkers()
{
	if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
	{
		SKIP("needs task workers");
	}
}

// The async runner must not launch a task for a processor that one it has launched excludes: such a task is launched for nothing.
// The execution here is written by hand, see TProcessingQueueDriver::RunRunnerGateControl.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelRunnerGateControl", "[Mass][ProcessingQueue][Model]")
{
	SkipWithoutTaskWorkers();
	const FString Mismatch = RunRunnerGateControl<FSuite>(EntityManager);
	INFO(*FString::Printf(TEXT("The async runner launches no task for a processor a launched one excludes (%s)"), *Mismatch));
	CHECK(Mismatch.IsEmpty());
}

// A queue executed by a processor of another queue has to finish and to leave no reservation behind in either.
// The execution here is written by hand, see TProcessingQueueDriver::RunNestedQueueControl.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelNestedQueueControl", "[Mass][ProcessingQueue][Model]")
{
	SkipWithoutTaskWorkers();
	const FString Mismatch = RunNestedQueueControl<FSuite>(EntityManager);
	INFO(*FString::Printf(TEXT("A queue executed by a processor of another queue finishes and leaves no reservation (%s)"), *Mismatch));
	CHECK(Mismatch.IsEmpty());
}

// A task that finds its processor excluded by one the main-thread runner claimed meanwhile has to return the processor to the queue.
// The execution here is written by hand, see TProcessingQueueDriver::RunReturnedClaimControl.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelReturnedClaimControl", "[Mass][ProcessingQueue][Model]")
{
	SkipWithoutTaskWorkers();
	const FString Mismatch = RunReturnedClaimControl<FSuite>(EntityManager);
	INFO(*FString::Printf(TEXT("A task whose processor got excluded returns it to the queue, and the processor still runs once (%s)"), *Mismatch));
	CHECK(Mismatch.IsEmpty());
}

// The queue has to finish an execution whatever the size of the scheduler's worker pool.
// On a small pool the workers that wait for a reservation are a share of the pool that matters.
// An execution that does not finish ends the process, with a fatal error of the driver's watchdog that names it.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::ProcessingQueue::ModelOnSmallWorkerPools", "[Mass][ProcessingQueue][Model]")
{
	struct FWorkerPool
	{
		uint32 NumForeground;
		uint32 NumBackground;
	};
	// the task graph starts one worker of each kind at least
	constexpr FWorkerPool Pools[] = { { 1, 1 }, { 1, 2 }, { 2, 2 } };

	SkipWithoutTaskWorkers();
	// what the task graph started the scheduler's workers with, which restarting them does not change
	const int32 NumForegroundToRestore = FTaskGraphInterface::Get().GetNumForegroundThreads();
	const int32 NumBackgroundToRestore = FTaskGraphInterface::Get().GetNumBackgroundThreads();
	ON_SCOPE_EXIT
	{
		LowLevelTasks::FScheduler::Get().RestartWorkers(NumForegroundToRestore, NumBackgroundToRestore, FThread::NonForkable
			, FPlatformAffinity::GetTaskThreadPriority(), FPlatformAffinity::GetTaskBPThreadPriority());
	};
	for (const FWorkerPool& Pool : Pools)
	{
		LowLevelTasks::FScheduler::Get().RestartWorkers(Pool.NumForeground, Pool.NumBackground);
		for (const int32 Seed : GetSeedsToRun())
		{
			const FProcessingQueueRunResult Result = RunDriver<FSuite>(EntityManager, Seed, EProcessingQueueModelVariant::Reference);
			INFO(*FString::Printf(TEXT("The processing queue agrees with the model on %u foreground and %u background workers (%s)")
				, Pool.NumForeground, Pool.NumBackground, *Result.Mismatch));
			CHECK(Result.Mismatch.IsEmpty());
		}

		const FString Mismatch = RunRunnerGateControl<FSuite>(EntityManager);
		INFO(*FString::Printf(TEXT("The async runner launches no task for a processor a launched one excludes, on %u + %u workers (%s)")
			, Pool.NumForeground, Pool.NumBackground, *Mismatch));
		CHECK(Mismatch.IsEmpty());

		const FString NestedMismatch = RunNestedQueueControl<FSuite>(EntityManager);
		INFO(*FString::Printf(TEXT("A queue executed by a processor of another queue finishes and leaves no reservation, on %u + %u workers (%s)")
			, Pool.NumForeground, Pool.NumBackground, *NestedMismatch));
		CHECK(NestedMismatch.IsEmpty());

		const FString ReturnedMismatch = RunReturnedClaimControl<FSuite>(EntityManager);
		INFO(*FString::Printf(TEXT("A task whose processor got excluded returns it to the queue, on %u + %u workers (%s)")
			, Pool.NumForeground, Pool.NumBackground, *ReturnedMismatch));
		CHECK(ReturnedMismatch.IsEmpty());
	}
}

#endif // MASS_DO_PARALLEL

} // namespace UE::Mass::LLT::ProcessingQueueModel

#endif // WITH_MASSENTITY_DEBUG
