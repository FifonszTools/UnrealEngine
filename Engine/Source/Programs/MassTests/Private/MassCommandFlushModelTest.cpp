// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassCommandFlushModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::CommandFlushModel
{

using namespace UE::Mass::ModelTests::CommandFlushModel;

TEST_CASE_METHOD(FMassLLTFixture, "Mass::Commands::FlushModel", "[Mass][Commands][Model]")
{
	FCommandFlushRunResult Total;

	const TArray<int32> SeedIndices = GetSeedIndicesToRun();
	{
		INFO("SingleSeedToRun names one of Seeds");
		CHECK(SeedIndices.Num() > 0);
	}

	for (const int32 SeedIndex : SeedIndices)
	{
		const FCommandFlushRunResult Result = FCommandFlushDriver(EntityManager.ToSharedRef(), SeedIndex, ECommandFlushModelVariant::Reference).Run();
		const int32 Seed = Seeds[SeedIndex];
		{
			INFO(*FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch));
			CHECK(Result.Mismatch.IsEmpty());
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// a run that stopped early says nothing about what the whole sequence reaches
			continue;
		}
		for (const FCoverageCheck& Check : PerSeedCoverageChecks)
		{
			INFO(*FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description));
			CHECK(Check.IsReached(Result));
		}
		AddToTotal(Total, Result);
	}

	{
		INFO("SingleSeedToRun is a local debugging aid: it skips the checks over all seeds below and is submitted as 0");
		CHECK(SingleSeedToRun == 0);
	}
	if (SingleSeedToRun == 0)
	{
		for (const FCoverageCheck& Check : AllSeedsCoverageChecks)
		{
			INFO(*FString::Printf(TEXT("The sequences %s"), Check.Description));
			CHECK(Check.IsReached(Total));
		}
	}
}

// The driver has to be able to tell a wrong scheduling from a right one.
// The entity manager is the same in every run here, the model is not: each known-bad variant must be reported, by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by the FlushModel case, not here.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::Commands::FlushModelKnownBadControl", "[Mass][Commands][Model]")
{
	const TArray<int32> SeedIndices = GetSeedIndicesToRun();
	{
		INFO("SingleSeedToRun names one of Seeds");
		CHECK(SeedIndices.Num() > 0);
	}

	for (const int32 SeedIndex : SeedIndices)
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FCommandFlushRunResult Result = FCommandFlushDriver(EntityManager.ToSharedRef(), SeedIndex, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description, Variant.ExpectedMismatch
				, Seeds[SeedIndex], *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::CommandFlushModel
