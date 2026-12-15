// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassSparseStorageModel.inl"

#if WITH_MASSENTITY_DEBUG

namespace FMassSparseStorageModelTest
{

using namespace UE::Mass::ModelTests::SparseStorageModel;

struct FSparseStorageModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FSparseStorageRunResult Result = FSparseStorageDriver(Seed, ESparseStorageModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The storage agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSparseStorageModelTest_Reference, "System.Mass.SparseStorage.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The storage is the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FSparseStorageModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FSparseStorageModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FSparseStorageRunResult Result = FSparseStorageDriver(Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSparseStorageModelTest_KnownBadControl, "System.Mass.SparseStorage.ModelKnownBadControl");

} // namespace FMassSparseStorageModelTest

#endif // WITH_MASSENTITY_DEBUG
