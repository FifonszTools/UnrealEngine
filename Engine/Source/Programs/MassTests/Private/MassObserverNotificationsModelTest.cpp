// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassObserverNotificationsModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::ObserverNotificationsModel
{

using namespace UE::Mass::ModelTests::ObserverNotificationsModel;

TEST_CASE_METHOD(FMassLLTFixture, "Mass::Observers::NotificationsModel", "[Mass][Observers][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FObserverNotificationsRunResult Result = RunDriver<UMassLLTProcessorBase>(EntityManager, Seed
			, EObserverNotificationsModelVariant::Reference);

		{
			INFO(*FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch));
			CHECK(Result.Mismatch.IsEmpty());
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// a run that stopped early says nothing about what the whole sequence reaches
			continue;
		}

		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			INFO(*FString::Printf(TEXT("Seed %d runs an operation that a model %s gets wrong"), Seed, Variant.Description));
			CHECK(Result.Coverage.NumOperationsVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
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
// The entity manager is the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::Observers::NotificationsModel, not here.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::Observers::NotificationsModelKnownBadControl", "[Mass][Observers][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FObserverNotificationsRunResult Result = RunDriver<UMassLLTProcessorBase>(EntityManager, Seed, Variant.Variant);
			INFO(*FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description, Variant.ExpectedMismatch, Seed
				, *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::ObserverNotificationsModel
