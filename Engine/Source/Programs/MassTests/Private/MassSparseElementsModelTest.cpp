// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassSparseElementsModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::SparseElementsModel
{

using namespace UE::Mass::ModelTests::SparseElementsModel;

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Model", "[Mass][SparseElements][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FSparseElementsRunResult Result = FSparseElementsDriver(EntityManager.ToSharedRef(), IntsArchetype, FloatsIntsArchetype, Seed
			, ESparseElementsModelVariant::Reference).Run();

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
// The entity manager is the same in every run here, the model is not:
// each known-bad variant must be reported, by the comparison it is there to demonstrate.
// That every seed reaches what a variant gets wrong is asserted by Mass::SparseElements::Model, not here.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::ModelKnownBadControl", "[Mass][SparseElements][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FSparseElementsRunResult Result = FSparseElementsDriver(EntityManager.ToSharedRef(), IntsArchetype, FloatsIntsArchetype, Seed
				, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::SparseElementsModel
