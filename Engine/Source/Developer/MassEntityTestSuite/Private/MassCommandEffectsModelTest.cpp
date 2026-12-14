// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassCommandEffectsModel.inl"

namespace FMassCommandEffectsModelTest
{

using namespace UE::Mass::ModelTests::CommandEffectsModel;

struct FCommandEffectsModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FCommandEffectsRunResult Result
				= FCommandEffectsDriver(EntityManager.ToSharedRef(), Seed, ECommandEffectsModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last flush
			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d runs a flush that a model %s gets wrong"), Seed, Variant.Description)
					, Result.Coverage.NumEntitiesVariantGetsWrong[static_cast<int32>(Variant.Variant)] > 0);
			}
			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCommandEffectsModelTest_Reference, "System.Mass.Commands.EffectsModel");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The entity manager is the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FCommandEffectsModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FCommandEffectsModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FCommandEffectsRunResult Result = FCommandEffectsDriver(EntityManager.ToSharedRef(), Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCommandEffectsModelTest_KnownBadControl, "System.Mass.Commands.EffectsModelKnownBadControl");

} // namespace FMassCommandEffectsModelTest
