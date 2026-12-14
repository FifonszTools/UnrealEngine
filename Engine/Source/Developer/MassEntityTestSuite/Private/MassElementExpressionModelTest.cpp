// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassElementExpressionModel.inl"

// the model compares the text form, which exists where WITH_MASS_EXPRESSION_SERIALIZATION is set
#if WITH_MASS_EXPRESSION_SERIALIZATION

namespace FMassElementExpressionModelTest
{

using namespace UE::Mass::ModelTests::ElementExpressionModel;

struct FElementExpressionModelTest_Reference : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			const FElementExpressionRunResult Result = FElementExpressionDriver(Seed, EModelVariant::Reference).Run();

			// returns on a mismatch, so the coverage below is only asserted for a run that reached its last step
			AITEST_TRUE(FString::Printf(TEXT("The expressions agree with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());

			for (const FPerSeedCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementExpressionModelTest_Reference, "System.Mass.ElementExpression.Model");

/**
 * The driver has to be able to tell a wrong implementation from a right one.
 * The expressions are the same in every run here, the model is not: each known-bad variant must be reported,
 * by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FElementExpressionModelTest_Reference, not here.
 * The test returns at the first variant that is not reported as expected.
 */
struct FElementExpressionModelTest_KnownBadControl : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const int32 Seed : GetSeedsToRun())
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FElementExpressionRunResult Result = FElementExpressionDriver(Seed, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported (seed %d): %s"), Variant.Description, Seed, *Result.Mismatch)
					, Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementExpressionModelTest_KnownBadControl, "System.Mass.ElementExpression.ModelKnownBadControl");

} // namespace FMassElementExpressionModelTest

#endif // WITH_MASS_EXPRESSION_SERIALIZATION
