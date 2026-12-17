// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassEntityApiModel.inl"
#include "ModelTests/MassEntityApiModelShrink.inl"

namespace FMassEntityApiModelShrinkTest
{

using namespace UE::Mass::ModelTests::EntityApiModel;

/**
 * A run that disagrees with the model has to come down to a few steps that all matter and read as what they do.
 * The runs shrunk here are the ones of known-bad variants, which disagree on every seed.
 * The test returns at the first run whose shrink does not hold.
 */
struct FEntityApiModelShrinkTest : FAITestBase
{
	virtual bool InstantTest() override
	{
		const FString NotTold = CheckStepDescriptions();
		AITEST_TRUE(FString::Printf(TEXT("The line of a step changes with every argument the driver reads (%s)"), *NotTold), NotTold.IsEmpty());

		for (const EEntityApiModelVariant VariantToShrink : ShrinkTestVariants)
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
IMPLEMENT_AI_INSTANT_TEST(FEntityApiModelShrinkTest, "System.Mass.EntityApi.ModelShrink");

} // namespace FMassEntityApiModelShrinkTest
