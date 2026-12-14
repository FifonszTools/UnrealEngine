// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassProcessingQueueModel.inl"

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

} // namespace UE::Mass::LLT::ProcessingQueueModel

#endif // WITH_MASSENTITY_DEBUG
