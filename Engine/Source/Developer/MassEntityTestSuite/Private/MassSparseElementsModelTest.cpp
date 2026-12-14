// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassSparseElementsModel.inl"

namespace FMassSparseElementsModelTest
{

using namespace UE::Mass::ModelTests::SparseElementsModel;

struct FSparseElementsModelTest_Reference : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FSparseElementsRunResult Result = FSparseElementsDriver(EntityManager.ToSharedRef(), IntsArchetype, FloatsIntsArchetype, Seed
				, ESparseElementsModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSparseElementsModelTest_Reference, "System.Mass.SparseElements.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The entity manager is the same in every run here, the model is not:
 * each known-bad variant must be reported, by the comparison it is there to demonstrate.
 * That every seed reaches what a variant gets wrong is asserted by FSparseElementsModelTest_Reference, not here.
 */
struct FSparseElementsModelTest_KnownBadControl : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FSparseElementsRunResult Result = FSparseElementsDriver(EntityManager.ToSharedRef(), IntsArchetype, FloatsIntsArchetype, Seed
					, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSparseElementsModelTest_KnownBadControl, "System.Mass.SparseElements.ModelKnownBadControl");

} // namespace FMassSparseElementsModelTest
