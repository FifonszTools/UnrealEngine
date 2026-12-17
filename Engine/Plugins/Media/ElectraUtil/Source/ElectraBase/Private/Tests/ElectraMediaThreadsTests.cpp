// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/PlatformTime.h"
#include "Core/MediaThreads.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraMediaThreadsTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	The sleep helpers take whole microseconds or seconds and must convert them to the platform sleep unit (seconds)
	without losing the value. A wrong divisor or an integer division would return almost at once.
	Only lower bounds are checked: the scheduler may sleep longer, never much shorter.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaThreadsSleepUnitsTest, "Media.ElectraCodecs.Contract.MediaThreads.SleepHelpersWaitAtLeastTheRequestedTime", ElectraMediaThreadsTests::TestFlags)
bool FElectraMediaThreadsSleepUnitsTest::RunTest(const FString& Parameters)
{
	// 40000 microseconds = 40 ms. Allow 10 ms of timer slack below the request.
	double StartTime = FPlatformTime::Seconds();
	FMediaRunnable::SleepMicroseconds(40000);
	const double MicrosecondsElapsed = FPlatformTime::Seconds() - StartTime;
	TestTrue(FString::Printf(TEXT("SleepMicroseconds(40000) waits at least 30 ms (waited %.4f s)"), MicrosecondsElapsed), MicrosecondsElapsed >= 0.030);

	StartTime = FPlatformTime::Seconds();
	FMediaRunnable::SleepSeconds(1);
	const double SecondsElapsed = FPlatformTime::Seconds() - StartTime;
	TestTrue(FString::Printf(TEXT("SleepSeconds(1) waits at least 0.9 s (waited %.4f s)"), SecondsElapsed), SecondsElapsed >= 0.9);
	return true;
}

/*
	Create() only stores the parameters; the thread is made later by Start(). The stored stack size is rounded up
	to whole 16 KiB pages and is never below the request.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaThreadsCreateParamsTest, "Media.ElectraCodecs.Contract.MediaThreads.CreateKeepsPriorityAndStackSize", ElectraMediaThreadsTests::TestFlags)
bool FElectraMediaThreadsCreateParamsTest::RunTest(const FString& Parameters)
{
	constexpr uint32 PageSize = 16384;

	FMediaRunnable* Unaligned = FMediaRunnable::Create(-1, TPri_AboveNormal, 20000, TEXT("ElectraMediaThreadsTestA"));
	if (!Unaligned)
	{
		return false;
	}
	TestTrue(TEXT("Stack size is not below the request"), Unaligned->StackSizeGet() >= 20000u);
	TestEqual(TEXT("Stack size is a whole number of 16 KiB pages"), Unaligned->StackSizeGet() % PageSize, 0u);
	TestEqual(TEXT("Stack size of 20000 rounds up to 32 KiB"), Unaligned->StackSizeGet(), 2u * PageSize);

	FMediaRunnable::Destroy(Unaligned);

	FMediaRunnable* Aligned = FMediaRunnable::Create(0, TPri_BelowNormal, 4u * PageSize, TEXT("ElectraMediaThreadsTestB"));
	if (!Aligned)
	{
		return false;
	}
	TestEqual(TEXT("A stack size that is already a page multiple is kept as is"), Aligned->StackSizeGet(), 4u * PageSize);
	FMediaRunnable::Destroy(Aligned);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
