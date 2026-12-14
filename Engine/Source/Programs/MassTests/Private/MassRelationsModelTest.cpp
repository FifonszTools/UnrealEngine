// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassRelationsModel.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::RelationsModel
{

using namespace UE::Mass::ModelTests::RelationsModel;

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Relations::Model", "[Mass][Relations][Model]")
{
	const FRelationTypeHandles TypeHandles = RegisterRelationTypes(*EntityManager);

	for (const int32 Seed : GetSeedsToRun())
	{
		const FRelationsRunResult Result = FRelationsDriver(EntityManager.ToSharedRef(), IntsArchetype, TypeHandles, Seed
			, ERelationsModelVariant::Reference).Run();

		{
			INFO(*FString::Printf(TEXT("The relation manager agrees with the model (%s)"), *Result.Mismatch));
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
// The relation manager is the same in every run here, the model is not: each known-bad variant must be reported,
// by the comparison named with it.
// That every seed reaches what a variant gets wrong is asserted by Mass::Relations::Model, not here.
// No variant is reported through the Has, ForEach and direct IsSubjectOfRelation comparisons or through the role map.
// The entity checks, the participant lists, the relation entity check or the IsSubjectOfRelationRecursive comparison report each one
// before the role map is compared,
// and the queries agree for the variant the relation entity check reports, because they skip the relations of participants that are not live.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Relations::ModelKnownBadControl", "[Mass][Relations][Model]")
{
	const FRelationTypeHandles TypeHandles = RegisterRelationTypes(*EntityManager);

	for (const int32 Seed : GetSeedsToRun())
	{
		for (const FKnownBadVariant& Variant : KnownBadVariants)
		{
			const FRelationsRunResult Result = FRelationsDriver(EntityManager.ToSharedRef(), IntsArchetype, TypeHandles, Seed
				, Variant.Variant).Run();
			INFO(*FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch));
			CHECK(Result.Mismatch.Contains(Variant.ExpectedMismatch));
		}
	}
}

} // namespace UE::Mass::LLT::RelationsModel
