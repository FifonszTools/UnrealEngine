// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassEntityApiModel.inl"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassEntityApiModelShrink.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::EntityApiModel
{

using namespace UE::Mass::ModelTests::EntityApiModel;

TEST_CASE("Mass::EntityApi::Model", "[Mass][EntityApi][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FEntityApiRunResult Result = FEntityApiDriver(GetTransientPackageAsObject(), Seed, EEntityApiModelVariant::Reference).Run();

		{
			// a run that disagrees is reported with the few of its steps that matter, when it disagrees again
			const FString Disagreement = Result.Mismatch.IsEmpty() ? FString()
				: ShrinkAndDescribeFailure(GetTransientPackageAsObject(), Seed, EEntityApiModelVariant::Reference, Result.Mismatch
					, MaxEvaluationsOnFailure);
			INFO(*FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Disagreement));
			CHECK(Result.Mismatch.IsEmpty());
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// a run that stopped early says nothing about what the whole sequence reaches
			continue;
		}

		for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
		{
			const int32 Count = Check.GetCount(Result.Coverage);
			INFO(*FString::Printf(TEXT("Seed %d %s (at least %d, got %d)"), Seed, Check.Description, Check.MinCount, Count));
			CHECK(Count >= Check.MinCount);
		}
	}
}

// The driver has to be able to tell a wrong implementation from a right one.
// The steps are the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::EntityApi::Model, not here.
// No variant shows that the comparison of an archetype handle with the one first met for its composition can fail,
// nor that the total entity and archetype counts can: a variant that changes those totals is reported first
// by a state, composition or per-archetype count comparison.
// Nor does one show that an archetype can hold an element that is none of the test's, or a shared instance another value than its own.
// The totals are compared only where WITH_MASSENTITY_DEBUG is set.
TEST_CASE("Mass::EntityApi::ModelKnownBadControl", "[Mass][EntityApi][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FEntityApiRunResult Result = FEntityApiDriver(GetTransientPackageAsObject(), Seed, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(IsReportedAs(Result.Mismatch, Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::EntityApiModel
