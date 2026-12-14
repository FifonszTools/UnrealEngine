// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassObserverNotificationsModel.inl"

namespace FMassObserverNotificationsModelTest
{

using namespace UE::Mass::ModelTests::ObserverNotificationsModel;

struct FObserverNotificationsModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FObserverNotificationsRunResult Result = RunDriver<UMassTestProcessorBase>(EntityManager, Seed
				, EObserverNotificationsModelVariant::Reference);

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d runs an operation that a model %s gets wrong"), Seed, Variant.Description)
					, Result.Coverage.NumOperationsVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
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
IMPLEMENT_AI_INSTANT_TEST(FObserverNotificationsModelTest_Reference, "System.Mass.Observers.NotificationsModel");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The entity manager is the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FObserverNotificationsModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FObserverNotificationsModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FObserverNotificationsRunResult Result = RunDriver<UMassTestProcessorBase>(EntityManager, Seed, Variant.Variant);
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description
					, Variant.ExpectedMismatch, Seed, *Result.Mismatch), Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FObserverNotificationsModelTest_KnownBadControl, "System.Mass.Observers.NotificationsModelKnownBadControl");

} // namespace FMassObserverNotificationsModelTest
