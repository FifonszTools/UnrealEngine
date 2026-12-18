// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/VersePath.h"
#include "Types/VerseCodeModelPath.h"
#include "VersePathHistory.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePathHistoryTest, "System.VerseCodeModelDebugger.VersePathHistory", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVersePathHistoryTest::RunTest(const FString& Parameters)
{
	const UE::Core::FVersePath First = MakeVersePath(TEXT("/History.test/first"));
	const UE::Core::FVersePath Second = MakeVersePath(TEXT("/History.test/second"));
	const UE::Core::FVersePath Third = MakeVersePath(TEXT("/History.test/third"));

	FVersePathHistory History;
	TestNull(TEXT("An empty history has nothing behind"), History.PeekBack());
	TestNull(TEXT("An empty history has nothing ahead"), History.PeekForward());
	TestNull(TEXT("An empty history does not go back"), History.GoBack());

	History.Visit(First);
	TestNull(TEXT("The first path has nothing behind"), History.PeekBack());

	History.Visit(Second);
	History.Visit(Second);
	History.Visit(Third);

	const UE::Core::FVersePath* Behind = History.PeekBack();
	TestTrue(TEXT("Second is behind Third: visiting the path shown twice records it once"), Behind != nullptr && *Behind == Second);
	TestNull(TEXT("The newest path has nothing ahead"), History.PeekForward());

	const UE::Core::FVersePath* Shown = History.GoBack();
	TestTrue(TEXT("Back from Third shows Second"), Shown != nullptr && *Shown == Second);
	Shown = History.GoBack();
	TestTrue(TEXT("Back from Second shows First"), Shown != nullptr && *Shown == First);
	TestNull(TEXT("The oldest path does not go back"), History.GoBack());

	const UE::Core::FVersePath* Ahead = History.PeekForward();
	TestTrue(TEXT("Second is ahead of First"), Ahead != nullptr && *Ahead == Second);
	Shown = History.GoForward();
	TestTrue(TEXT("Forward from First shows Second"), Shown != nullptr && *Shown == Second);

	History.Visit(First);
	TestNull(TEXT("A visit while stepped back drops the paths ahead"), History.PeekForward());
	Behind = History.PeekBack();
	TestTrue(TEXT("The path left by that visit is behind it"), Behind != nullptr && *Behind == Second);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
