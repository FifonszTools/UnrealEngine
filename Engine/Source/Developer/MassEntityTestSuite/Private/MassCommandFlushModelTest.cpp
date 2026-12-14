// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "ModelTests/MassCommandFlushModel.inl"

namespace FMassCommandFlushModelTest
{

using namespace UE::Mass::ModelTests::CommandFlushModel;

struct FCommandFlushModelTest_Reference : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		FCommandFlushRunResult Total;

		const TArray<int32> SeedIndices = GetSeedIndicesToRun();
		AITEST_TRUE("SingleSeedToRun names one of Seeds", SeedIndices.Num() > 0);

		for (const int32 SeedIndex : SeedIndices)
		{
			const FCommandFlushRunResult Result = FCommandFlushDriver(EntityManager.ToSharedRef(), SeedIndex
				, ECommandFlushModelVariant::Reference).Run();
			const int32 Seed = Seeds[SeedIndex];

			AITEST_TRUE(FString::Printf(TEXT("The entity manager agrees with the model (%s)"), *Result.Mismatch), Result.Mismatch.IsEmpty());
			for (const FCoverageCheck& Check : PerSeedCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("Seed %d %s"), Seed, Check.Description), Check.IsReached(Result));
			}
			AddToTotal(Total, Result);
		}

		AITEST_TRUE("SingleSeedToRun is a local debugging aid: it skips the checks over all seeds below and is submitted as 0", SingleSeedToRun == 0);
		if (SingleSeedToRun == 0)
		{
			for (const FCoverageCheck& Check : AllSeedsCoverageChecks)
			{
				AITEST_TRUE(FString::Printf(TEXT("The sequences %s"), Check.Description), Check.IsReached(Total));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCommandFlushModelTest_Reference, "System.Mass.Commands.FlushModel");

/**
 * The driver has to be able to tell a wrong scheduling from a right one.
 * The entity manager is the same in every run here, the model is not: each known-bad variant must be reported, by the comparison named with it.
 * That every seed reaches what a variant gets wrong is asserted by FCommandFlushModelTest_Reference, not here.
 */
struct FCommandFlushModelTest_KnownBadControl : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		const TArray<int32> SeedIndices = GetSeedIndicesToRun();
		AITEST_TRUE("SingleSeedToRun names one of Seeds", SeedIndices.Num() > 0);

		for (const int32 SeedIndex : SeedIndices)
		{
			for (const FKnownBadVariant& Variant : KnownBadVariants)
			{
				const FCommandFlushRunResult Result = FCommandFlushDriver(EntityManager.ToSharedRef(), SeedIndex, Variant.Variant).Run();
				AITEST_TRUE(FString::Printf(TEXT("A model %s is reported as '%s' (seed %d, got: %s)"), Variant.Description, Variant.ExpectedMismatch
					, Seeds[SeedIndex], *Result.Mismatch), Result.Mismatch.Contains(Variant.ExpectedMismatch));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCommandFlushModelTest_KnownBadControl, "System.Mass.Commands.FlushModelKnownBadControl");

} // namespace FMassCommandFlushModelTest
