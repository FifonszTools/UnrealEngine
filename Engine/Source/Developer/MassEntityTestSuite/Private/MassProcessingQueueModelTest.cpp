// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassProcessingQueueModel.inl"

#if WITH_MASSENTITY_DEBUG

namespace FMassProcessingQueueModelTest
{

using namespace UE::Mass::ModelTests::ProcessingQueueModel;

struct FSuite
{
	using FProcessorBase = UMassTestProcessorBase;
	using FOneQueryProcessor = UMassTestProcessor_A;
	using FTwoQueryProcessor = UMassTestProcessor_TwoQueries;
	using FSubsystems = std::tuple<UMassTestWorldSubsystem, UMassTestEngineSubsystem>;
};

struct FProcessingQueueModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FProcessingQueueRunResult Result = RunDriver<FSuite>(EntityManager, Seed, EProcessingQueueModelVariant::Reference);

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last scenario
			AITEST_TRUE(FString::Printf(TEXT("The processing queue agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d makes a comparison that a model %s gets wrong"), Seed, Variant.Description)
					, Result.Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
			}
			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}

		AITEST_TRUE(TEXT("SingleSeedToRun is a local debugging aid and is submitted as 0"), SingleSeedToRun == 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_Reference, "System.Mass.ProcessingQueue.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The processing queue is the same in every run here, the model is not: each known-bad variant must be reported,
 * by a comparison its ExpectedMismatch names.
 * That every seed reaches what a variant gets wrong is asserted by FProcessingQueueModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FProcessingQueueModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FProcessingQueueRunResult Result = RunDriver<FSuite>(EntityManager, Seed, Variant.Variant);
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description
					, Variant.ExpectedMismatch, Seed, *Result.Mismatch), Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_KnownBadControl, "System.Mass.ProcessingQueue.ModelKnownBadControl");

/**
 * The comparisons of an execution that depend on the schedule of a real queue have to report what they are there for.
 * The executions here are written by hand: each control must be reported by the comparison its ExpectedMismatch names, or pass if it has none.
 * The test returns at the first control that is not reported as expected.
 */
struct FProcessingQueueModelTest_ExecutionCheckControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const FExecutionCheckControl& Control : ExecutionCheckControls)
		{
			const FString Mismatch = RunExecutionCheckControl(EntityManager, Control.Control);
			AITEST_TRUE(FString::Printf(TEXT("An execution %s is reported as '%s' (got: %s)"), Control.Description
				, Control.ExpectedMismatch ? Control.ExpectedMismatch : TEXT(""), *Mismatch)
				, Control.ExpectedMismatch ? Mismatch.Contains(Control.ExpectedMismatch) : Mismatch.IsEmpty());
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_ExecutionCheckControl, "System.Mass.ProcessingQueue.ModelExecutionCheckControl");

#if MASS_DO_PARALLEL

/** @return whether the scheduler has task workers, after a warning through TestRunner when it has none */
static bool HasTaskWorkersOrWarn(FAutomationTestBase& TestRunner)
{
	if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
	{
		TestRunner.AddWarning(TEXT("The scheduler has no task workers in this run, so the control is not exercised"));
		return false;
	}
	return true;
}

/**
 * The async runner must not launch a task for a processor that one it has launched excludes: such a task is launched for nothing.
 * The execution here is written by hand, see TProcessingQueueDriver::RunRunnerGateControl.
 */
struct FProcessingQueueModelTest_RunnerGateControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		if (!HasTaskWorkersOrWarn(GetTestRunner()))
		{
			return true;
		}
		const FString Mismatch = RunRunnerGateControl<FSuite>(EntityManager);
		AITEST_TRUE(FString::Printf(TEXT("The async runner launches no task for a processor a launched one excludes (%s)"), *Mismatch)
			, Mismatch.IsEmpty());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_RunnerGateControl, "System.Mass.ProcessingQueue.ModelRunnerGateControl");

/**
 * A queue executed by a processor of another queue has to finish and to leave no reservation behind in either.
 * The execution here is written by hand, see TProcessingQueueDriver::RunNestedQueueControl.
 */
struct FProcessingQueueModelTest_NestedQueueControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		if (!HasTaskWorkersOrWarn(GetTestRunner()))
		{
			return true;
		}
		const FString Mismatch = RunNestedQueueControl<FSuite>(EntityManager);
		AITEST_TRUE(FString::Printf(TEXT("A queue executed by a processor of another queue finishes and leaves no reservation (%s)"), *Mismatch)
			, Mismatch.IsEmpty());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_NestedQueueControl, "System.Mass.ProcessingQueue.ModelNestedQueueControl");

/**
 * A task that finds its processor excluded by one the main-thread runner claimed meanwhile has to return the processor to the queue.
 * The execution here is written by hand, see TProcessingQueueDriver::RunReturnedClaimControl.
 */
struct FProcessingQueueModelTest_ReturnedClaimControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		if (!HasTaskWorkersOrWarn(GetTestRunner()))
		{
			return true;
		}
		const FString Mismatch = RunReturnedClaimControl<FSuite>(EntityManager);
		AITEST_TRUE(FString::Printf(TEXT("A task whose processor got excluded returns it to the queue, and the processor still runs once (%s)")
			, *Mismatch), Mismatch.IsEmpty());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FProcessingQueueModelTest_ReturnedClaimControl, "System.Mass.ProcessingQueue.ModelReturnedClaimControl");

#endif // MASS_DO_PARALLEL

} // namespace FMassProcessingQueueModelTest

#endif // WITH_MASSENTITY_DEBUG
