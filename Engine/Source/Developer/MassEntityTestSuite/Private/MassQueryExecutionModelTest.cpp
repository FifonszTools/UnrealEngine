// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassQueryExecutionModel.inl"
#include "ModelTests/MassQueryExecutionModelShrink.inl"

namespace FMassQueryExecutionModelTest
{

using namespace UE::Mass::ModelTests::QueryExecutionModel;

struct FQueryExecutionModelTest_Reference : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FQueryExecutionRunResult Result = FQueryExecutionDriver(FAITestHelpers::GetWorld(), Seed
				, EQueryExecutionModelVariant::Reference).Run();

			// a run that disagrees is reported with the few of its steps that matter, when it disagrees again
			const FString Disagreement = Result.Mismatch.IsEmpty() ? FString()
				: ShrinkAndDescribeFailure(FAITestHelpers::GetWorld(), Seed, EQueryExecutionModelVariant::Reference, Result.Mismatch
					, MaxEvaluationsOnFailure);
			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The query runs agree with the model (%s)"), *Disagreement), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FQueryExecutionModelTest_Reference, "System.Mass.QueryExecution.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The steps are the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FQueryExecutionModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FQueryExecutionModelTest_KnownBadControl : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FQueryExecutionRunResult Result = FQueryExecutionDriver(FAITestHelpers::GetWorld(), Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, IsReportedAs(Result.Mismatch, Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FQueryExecutionModelTest_KnownBadControl, "System.Mass.QueryExecution.ModelKnownBadControl");

} // namespace FMassQueryExecutionModelTest
