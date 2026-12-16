// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Trace/ChaosVDTraceProvider.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDLoadOptionsTest,
	"ChaosVDToolset.Engine.LoadOptions",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDLoadOptionsTest::RunTest(const FString& Parameters)
{
	const FString SessionA = TEXT("ChaosVDToolsetTest_SessionA");
	const FString SessionB = TEXT("ChaosVDToolsetTest_SessionB");

	FChaosVDTraceLoadOptions Options;
	Options.bSuppressInteractiveDialogs = true;
	FChaosVDTraceProvider::SetLoadOptionsForSession(SessionA, Options);

	const FChaosVDTraceLoadOptions ReadA = FChaosVDTraceProvider::GetLoadOptionsForSession(SessionA);
	TestTrue(TEXT("Session A suppresses dialogs"), ReadA.bSuppressInteractiveDialogs);

	const FChaosVDTraceLoadOptions ReadB = FChaosVDTraceProvider::GetLoadOptionsForSession(SessionB);
	TestFalse(TEXT("An unknown session shows dialogs"), ReadB.bSuppressInteractiveDialogs);

	FChaosVDTraceProvider::ClearLoadOptionsForSession(SessionA);
	const FChaosVDTraceLoadOptions ClearedA = FChaosVDTraceProvider::GetLoadOptionsForSession(SessionA);
	TestFalse(TEXT("A cleared session shows dialogs"), ClearedA.bSuppressInteractiveDialogs);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
