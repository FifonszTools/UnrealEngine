// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassQueryExecutionModel.inl"
#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassQueryExecutionModelShrink.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::QueryExecutionModelShrink
{

using namespace UE::Mass::ModelTests::QueryExecutionModel;

// A run that disagrees with the model has to come down to a few steps that all matter and read as what they do.
// The runs shrunk here are the ones of known-bad variants, which disagree on every seed.
TEST_CASE("Mass::QueryExecution::ModelShrink", "[Mass][QueryExecution][ModelShrink]")
{
	{
		const FString NotTold = CheckStepDescriptions();
		INFO(*FString::Printf(TEXT("The line of a step changes with every argument the driver reads (%s)"), *NotTold));
		CHECK(NotTold.IsEmpty());
	}
	for (const EQueryExecutionModelVariant VariantToShrink : ShrinkTestVariants)
	{
		const FKnownBadVariant& Variant = KnownBadVariants[static_cast<int32>(VariantToShrink) - 1];
		for (const int32 Seed : ShrinkTestSeeds)
		{
			FShrunkFailure Failure;
			const FString NotHeld = CheckShrunkFailure(GetTransientPackageAsObject(), Seed, Variant, Failure);
			INFO(*FString::Printf(TEXT("The failing run of a model %s shrinks to steps that all matter (seed %d): %s"), Variant.Description, Seed
				, *NotHeld));
			CHECK(NotHeld.IsEmpty());
		}
	}
}

} // namespace UE::Mass::LLT::QueryExecutionModelShrink
