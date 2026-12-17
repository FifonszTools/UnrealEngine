// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassQueryExecutionModel.inl"
#include "ModelTests/MassQueryExecutionModelShrink.inl"

namespace FMassQueryExecutionModelShrinkTest
{

using namespace UE::Mass::ModelTests::QueryExecutionModel;

/**
 * A run that disagrees with the model has to come down to a few steps that all matter and read as what they do.
 * The runs shrunk here are the ones of known-bad variants, which disagree on every seed.
 * The test returns at the first run whose shrink does not hold.
 */
struct FQueryExecutionModelShrinkTest : FAITestBase
{
	virtual bool InstantTest() override
	{
		const FString NotTold = CheckStepDescriptions();
		AITEST_TRUE(FString::Printf(TEXT("The line of a step changes with every argument the driver reads (%s)"), *NotTold), NotTold.IsEmpty());

		for (const EQueryExecutionModelVariant VariantToShrink : ShrinkTestVariants)
		{
			const FKnownBadVariant& Variant = KnownBadVariants[static_cast<int32>(VariantToShrink) - 1];
			for (const int32 Seed : ShrinkTestSeeds)
			{
				FShrunkFailure Failure;
				const FString NotHeld = CheckShrunkFailure(FAITestHelpers::GetWorld(), Seed, Variant, Failure);
				AITEST_TRUE(FString::Printf(TEXT("The failing run of a model %s shrinks to steps that all matter (seed %d): %s")
					, Variant.Description, Seed, *NotHeld), NotHeld.IsEmpty());
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FQueryExecutionModelShrinkTest, "System.Mass.QueryExecution.ModelShrink");

} // namespace FMassQueryExecutionModelShrinkTest
