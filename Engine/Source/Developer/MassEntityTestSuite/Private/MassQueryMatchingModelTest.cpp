// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassQueryMatchingModel.inl"

namespace FMassQueryMatchingModelTest
{

using namespace UE::Mass::ModelTests::QueryMatchingModel;

struct FQueryMatchingModelTest_Reference : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FQueryMatchingRunResult Result = FQueryMatchingDriver(FAITestHelpers::GetWorld(), Seed
				, EQueryMatchingModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The queries agree with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FQueryMatchingModelTest_Reference, "System.Mass.QueryMatching.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The queries are the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FQueryMatchingModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FQueryMatchingModelTest_KnownBadControl : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FQueryMatchingRunResult Result = FQueryMatchingDriver(FAITestHelpers::GetWorld(), Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FQueryMatchingModelTest_KnownBadControl, "System.Mass.QueryMatching.ModelKnownBadControl");

} // namespace FMassQueryMatchingModelTest
