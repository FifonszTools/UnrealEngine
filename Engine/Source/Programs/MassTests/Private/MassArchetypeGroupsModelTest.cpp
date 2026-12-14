// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassArchetypeGroupsModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::ArchetypeGroupsModel
{

using namespace UE::Mass::ModelTests::ArchetypeGroupsModel;

TEST_CASE("Mass::ArchetypeGroups::Model", "[Mass][ArchetypeGroups][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		const FArchetypeGroupsRunResult Result = FArchetypeGroupsDriver(GetTransientPackageAsObject(), Seed
			, EArchetypeGroupsModelVariant::Reference).Run();

		{
			INFO(*FString::Printf(TEXT("The values and the entities agree with the model (%s)"), *Result.Mismatch));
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
// The values and the entities are the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::ArchetypeGroups::Model, not here.
TEST_CASE("Mass::ArchetypeGroups::ModelKnownBadControl", "[Mass][ArchetypeGroups][Model]")
{
	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FArchetypeGroupsRunResult Result = FArchetypeGroupsDriver(GetTransientPackageAsObject(), Seed, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(IsReportedAs(Result.Mismatch, Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::ArchetypeGroupsModel
