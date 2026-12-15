// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "ModelTests/MassModelTraceShrinkChecks.inl"

namespace FMassModelTraceShrinkTest
{

using namespace UE::Mass::ModelTests::TraceShrinkChecks;

/** The test returns at the first check that does not hold. */
struct FModelTraceShrinkTest_Checks : FAITestBase
{
	virtual bool InstantTest() override
	{
		for (const FTraceShrinkCheck& Check : TraceShrinkChecks)
		{
			const FString Failure = Check.Run();
			AITEST_TRUE(FString::Printf(TEXT("The trace shrinker %s (%s)"), Check.Description, *Failure), Failure.IsEmpty());
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FModelTraceShrinkTest_Checks, "System.Mass.ModelTraceShrink");

} // namespace FMassModelTraceShrinkTest
