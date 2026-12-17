// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Core/MediaSemaphore.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	A timed obtain with no time budget (zero or negative microseconds) must fail at once when no unit is available,
	must leave the count unchanged, and must still succeed at once when a unit is available.
	A negative budget must be rejected before it reaches FEvent::Wait, which checks for a non-negative wait time.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSemaphoreNonPositiveTimeoutTest, "Media.ElectraCodecs.Contract.Semaphore.NonPositiveTimeoutFailsAtOnce", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSemaphoreNonPositiveTimeoutTest::RunTest(const FString& Parameters)
{
	FMediaSemaphore Semaphore(0);

	const double StartSeconds = FPlatformTime::Seconds();
	const bool bZeroObtained = Semaphore.Obtain(0);
	const bool bNegativeObtained = Semaphore.Obtain(-1000);
	const double ElapsedSeconds = FPlatformTime::Seconds() - StartSeconds;

	TestFalse(TEXT("Obtain with a zero timeout on an empty semaphore fails"), bZeroObtained);
	TestFalse(TEXT("Obtain with a negative timeout on an empty semaphore fails"), bNegativeObtained);
	TestTrue(TEXT("Obtain with no time budget returns without waiting"), ElapsedSeconds < 1.0);
	TestEqual(TEXT("Failed obtains leave the count unchanged"), Semaphore.CurrentCount(), 0);

	Semaphore.Release();
	TestTrue(TEXT("Obtain with a zero timeout succeeds when a unit is available"), Semaphore.Obtain(0));
	TestEqual(TEXT("The successful obtain takes the unit"), Semaphore.CurrentCount(), 0);
	TestFalse(TEXT("A second zero-timeout obtain fails once the unit is taken"), Semaphore.Obtain(0));
	TestEqual(TEXT("The count stays at zero after the failed obtain"), Semaphore.CurrentCount(), 0);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
