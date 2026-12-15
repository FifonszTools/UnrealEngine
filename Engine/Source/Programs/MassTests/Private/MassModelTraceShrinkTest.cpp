// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "../../../Developer/MassEntityTestSuite/Private/ModelTests/MassModelTraceShrinkChecks.inl"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

namespace UE::Mass::LLT::ModelTraceShrink
{

using namespace UE::Mass::ModelTests::TraceShrinkChecks;

TEST_CASE("Mass::ModelTraceShrink", "[Mass][ModelTraceShrink]")
{
	for (const FTraceShrinkCheck& Check : TraceShrinkChecks)
	{
		const FString Failure = Check.Run();
		INFO(*FString::Printf(TEXT("The trace shrinker %s (%s)"), Check.Description, *Failure));
		CHECK(Failure.IsEmpty());
	}
}

} // namespace UE::Mass::LLT::ModelTraceShrink
