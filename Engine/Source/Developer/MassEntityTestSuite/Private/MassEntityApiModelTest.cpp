// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassEntityApiModel.inl"
#include "ModelTests/MassEntityApiModelShrink.inl"

namespace FMassEntityApiModelTest
{

using namespace UE::Mass::ModelTests::EntityApiModel;

struct FEntityApiModelTest_Reference : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FEntityApiRunResult Result = FEntityApiDriver(FAITestHelpers::GetWorld(), Seed, EEntityApiModelVariant::Reference).Run();

			// a run that disagrees is reported with the few of its steps that matter, when it disagrees again
			const FString Disagreement = Result.Mismatch.IsEmpty() ? FString()
				: ShrinkAndDescribeFailure(FAITestHelpers::GetWorld(), Seed, EEntityApiModelVariant::Reference, Result.Mismatch
					, MaxEvaluationsOnFailure);
			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Disagreement), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				const int32 Count = Check.GetCount(Result.Coverage);
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s (at least %d, got %d)"), Seed, Check.Description, Check.MinCount, Count)
					, Count >= Check.MinCount);
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FEntityApiModelTest_Reference, "System.Mass.EntityApi.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The steps are the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FEntityApiModelTest_Reference, not here.
 * No variant shows that the comparison of an archetype handle with the one first met for its composition can fail,
 * nor that the total entity and archetype counts can: a variant that changes those totals is reported first
 * by a state, composition or per-archetype count comparison.
 * Nor does one show that an archetype can hold an element that is none of the test's, or a shared instance another value than its own.
 * The totals are compared only where WITH_MASSENTITY_DEBUG is set.
 * The test returns at the first variant that is not reported as expected.
 */
struct FEntityApiModelTest_KnownBadControl : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FEntityApiRunResult Result = FEntityApiDriver(FAITestHelpers::GetWorld(), Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, IsReportedAs(Result.Mismatch, Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FEntityApiModelTest_KnownBadControl, "System.Mass.EntityApi.ModelKnownBadControl");

} // namespace FMassEntityApiModelTest
