// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassQueryExecutionModel.inl"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassQueryExecutionModelShrink.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::QueryExecutionModel
{

using namespace UE::Mass::ModelTests::QueryExecutionModel;

TEST_CASE("Mass::QueryExecution::Model", "[Mass][QueryExecution][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FQueryExecutionRunResult Result = FQueryExecutionDriver(GetTransientPackageAsObject(), Seed
			, EQueryExecutionModelVariant::Reference).Run();

		{
			// a run that disagrees is reported with the few of its steps that matter, when it disagrees again
			const FString Disagreement = Result.Mismatch.IsEmpty() ? FString()
				: ShrinkAndDescribeFailure(GetTransientPackageAsObject(), Seed, EQueryExecutionModelVariant::Reference, Result.Mismatch
					, MaxEvaluationsOnFailure);
			INFO(*FString::Printf(TEXT("The query runs agree with the model (%s)"), *Disagreement));
			CHECK(Result.Mismatch.IsEmpty());
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// a run that stopped early says nothing about what the whole sequence reaches
			continue;
		}

		for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
		{
			INFO(*FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description));
			CHECK(Check.IsReached(Result));
		}
	}
}

// The driver has to be able to tell a wrong implementation from a right one.
// The steps are the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::QueryExecution::Model, not here.
TEST_CASE("Mass::QueryExecution::ModelKnownBadControl", "[Mass][QueryExecution][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FQueryExecutionRunResult Result = FQueryExecutionDriver(GetTransientPackageAsObject(), Seed, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(IsReportedAs(Result.Mismatch, Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::QueryExecutionModel
