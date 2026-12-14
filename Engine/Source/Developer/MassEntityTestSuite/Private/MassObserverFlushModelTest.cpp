// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassObserverFlushModel.inl"

namespace FMassObserverFlushModelTest
{

using namespace UE::Mass::ModelTests::ObserverFlushModel;

struct FObserverFlushModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FObserverFlushRunResult Result = RunDriver<UMassTestProcessorBase>(EntityManager, Seed, EObserverFlushModelVariant::Reference);

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d makes a flush that a model %s gets wrong"), Seed, Variant.Description)
					, Result.Coverage.NumFlushesVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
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
IMPLEMENT_AI_INSTANT_TEST(FObserverFlushModelTest_Reference, "System.Mass.Observers.FlushModel");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The entity manager is the same in every run here, the model is not: each known-bad variant must be reported,
 * by a comparison its ExpectedMismatch names.
 * That every seed reaches what a variant gets wrong is asserted by FObserverFlushModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FObserverFlushModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FObserverFlushRunResult Result = RunDriver<UMassTestProcessorBase>(EntityManager, Seed, Variant.Variant);
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description
					, Variant.ExpectedMismatch, Seed, *Result.Mismatch), Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FObserverFlushModelTest_KnownBadControl, "System.Mass.Observers.FlushModelKnownBadControl");

} // namespace FMassObserverFlushModelTest
