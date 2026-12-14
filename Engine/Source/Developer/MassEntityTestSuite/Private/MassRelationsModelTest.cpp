// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassRelationsModel.inl"

namespace FMassRelationsModelTest
{

using namespace UE::Mass::ModelTests::RelationsModel;

struct FRelationsModelTest_Reference : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FRelationTypeHandles TypeHandles = RegisterRelationTypes(*EntityManager);

		for (const int32 Seed : GetSeedsToRun())
		{
			const FRelationsRunResult Result = FRelationsDriver(EntityManager.ToSharedRef(), IntsArchetype, TypeHandles, Seed
				, ERelationsModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The relation manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FRelationsModelTest_Reference, "System.Mass.Relations.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The relation manager is the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FRelationsModelTest_Reference, not here.
 * No variant is reported through the Has, ForEach and direct IsSubjectOfRelation comparisons or through the role map.
 * The entity checks, the participant lists, the relation entity check or the IsSubjectOfRelationRecursive comparison report each one
 * before the role map is compared,
 * and the queries agree for the variant the relation entity check reports, because they skip the relations of participants that are not live.
 * The test returns at the first variant that is not reported as expected.
 */
struct FRelationsModelTest_KnownBadControl : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FRelationTypeHandles TypeHandles = RegisterRelationTypes(*EntityManager);

		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FRelationsRunResult Result = FRelationsDriver(EntityManager.ToSharedRef(), IntsArchetype, TypeHandles, Seed
					, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FRelationsModelTest_KnownBadControl, "System.Mass.Relations.ModelKnownBadControl");

} // namespace FMassRelationsModelTest
