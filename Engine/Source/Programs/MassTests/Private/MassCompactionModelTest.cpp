// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassCompactionModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::CompactionModel
{

using namespace UE::Mass::ModelTests::CompactionModel;

TEST_CASE_METHOD(FMassLLTFixture, "Mass::Compaction::Model", "[Mass][Compaction][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FCompactionRunResult Result = FCompactionDriver(EntityManager.ToSharedRef(), Seed, ECompactionModelVariant::Reference).Run();

		{
			INFO(*FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch));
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
// The entity manager is the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::Compaction::Model, not here.
TEST_CASE_METHOD(FMassLLTFixture, "Mass::Compaction::ModelKnownBadControl", "[Mass][Compaction][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FCompactionRunResult Result = FCompactionDriver(EntityManager.ToSharedRef(), Seed, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::CompactionModel
