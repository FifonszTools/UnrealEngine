// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER && PLATFORM_DESKTOP

#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SWindow.h"

namespace UE::Slate::Test::ModifierKeysOverride
{
	/** True, after noting the skip, when nothing initialized Slate, eg: a program or a commandlet running automation. */
	bool SkipWithoutSlate(FAutomationTestBase& Test)
	{
		if (FSlateApplication::IsInitialized())
		{
			return false;
		}
		Test.AddInfo(TEXT("Skipped: needs an initialized FSlateApplication."));
		return true;
	}

	FModifierKeysState MakeModifierKeys(bool bLeftShift, bool bLeftControl)
	{
		return FModifierKeysState(bLeftShift, false, bLeftControl, false, false, false, false, false, false);
	}

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext
		| EAutomationTestFlags::ProgramContext | EAutomationTestFlags::LowPriority | EAutomationTestFlags::EngineFilter;

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateModifierKeysOverrideNestingTest, "Slate.Input.ModifierKeysOverride.ScopesNestAndRestore", TestFlags)

	bool FSlateModifierKeysOverrideNestingTest::RunTest(const FString& Parameters)
	{
		if (SkipWithoutSlate(*this))
		{
			return true;
		}

		// Whatever the platform reports, eg: a key the person running the test is holding, must come back unchanged.
		FSlateApplication& SlateApplication = FSlateApplication::Get();
		const FModifierKeysState Before = SlateApplication.GetModifierKeys();
		{
			FSlateApplication::FScopedModifierKeysOverride ShiftScope(MakeModifierKeys(/*bLeftShift*/ true, /*bLeftControl*/ false));
			TestTrue(TEXT("The scope makes the application report Shift"), SlateApplication.GetModifierKeys().IsLeftShiftDown());
			TestFalse(TEXT("The scope replaces the state, so Control is up"), SlateApplication.GetModifierKeys().IsControlDown());
			{
				FSlateApplication::FScopedModifierKeysOverride ControlScope(MakeModifierKeys(/*bLeftShift*/ false, /*bLeftControl*/ true));
				TestTrue(TEXT("The inner scope wins: Control is down"), SlateApplication.GetModifierKeys().IsLeftControlDown());
				TestFalse(TEXT("The inner scope wins: Shift is up"), SlateApplication.GetModifierKeys().IsShiftDown());
			}
			TestTrue(TEXT("The outer scope is back once the inner one ends"), SlateApplication.GetModifierKeys().IsLeftShiftDown());
			TestFalse(TEXT("The inner scope's Control is gone"), SlateApplication.GetModifierKeys().IsControlDown());
		}

		const FModifierKeysState After = SlateApplication.GetModifierKeys();
		TestEqual(TEXT("Shift is as the platform reported it"), After.IsShiftDown(), Before.IsShiftDown());
		TestEqual(TEXT("Control is as the platform reported it"), After.IsControlDown(), Before.IsControlDown());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateModifierKeysOverrideEventTest, "Slate.Input.ModifierKeysOverride.EventsKeepTheirOwnModifiers", TestFlags)

	bool FSlateModifierKeysOverrideEventTest::RunTest(const FString& Parameters)
	{
		if (SkipWithoutSlate(*this))
		{
			return true;
		}

		// The override changes what the application reports, never an event a sender already built.
		FSlateApplication& SlateApplication = FSlateApplication::Get();
		const FKeyEvent PlainKey(EKeys::A, FModifierKeysState(), SlateApplication.GetUserIndexForKeyboard(), /*bInIsRepeat*/ false, 0, 0);
		FSlateApplication::FScopedModifierKeysOverride ShiftScope(MakeModifierKeys(/*bLeftShift*/ true, /*bLeftControl*/ false));
		TestTrue(TEXT("The application reports Shift"), SlateApplication.GetModifierKeys().IsShiftDown());
		TestFalse(TEXT("The event keeps the modifiers it was built with"), PlainKey.GetModifierKeys().IsShiftDown());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateModifierKeysOverrideModalTest, "Slate.Input.ModifierKeysOverride.SuspendedWhileAModalWindowBlocks", TestFlags)

	bool FSlateModifierKeysOverrideModalTest::RunTest(const FString& Parameters)
	{
		if (SkipWithoutSlate(*this))
		{
			return true;
		}

		FSlateApplication& SlateApplication = FSlateApplication::Get();
		// Under an unattended script, eg: a tool call running the tests, AddModalWindow cancels the window and logs an error.
		if (!SlateApplication.CanAddModalWindow() || SlateApplication.GetActiveModalWindow().IsValid() || UE::IsRunningUnattendedScript())
		{
			AddInfo(TEXT("Skipped: needs to open a modal window, with none open and modal UI allowed."));
			return true;
		}

		// As a synthetic Shift+Control click whose handler opens a modal dialog: whoever uses the dialog reads the real keys.
		const FModifierKeysState Before = SlateApplication.GetModifierKeys();
		const TSharedRef<SWindow> ModalWindow = SNew(SWindow).ClientSize(FVector2f(200.f, 100.f));
		TOptional<FModifierKeysState> DuringModalLoop;
		const FDelegateHandle TickHandle = SlateApplication.GetOnModalLoopTickEvent().AddLambda([&DuringModalLoop, &ModalWindow](float DeltaTime)
		{
			if (!DuringModalLoop.IsSet())
			{
				DuringModalLoop = FSlateApplication::Get().GetModifierKeys();
				ModalWindow->RequestDestroyWindow();
			}
		});

		{
			FSlateApplication::FScopedModifierKeysOverride ShiftControlScope(MakeModifierKeys(/*bLeftShift*/ true, /*bLeftControl*/ true));
			SlateApplication.AddModalWindow(ModalWindow, nullptr);
			TestTrue(TEXT("The scope is back once the modal window closes"), SlateApplication.GetModifierKeys().IsLeftShiftDown());
		}
		SlateApplication.GetOnModalLoopTickEvent().Remove(TickHandle);

		if (TestTrue(TEXT("The modal loop ran"), DuringModalLoop.IsSet()))
		{
			TestEqual(TEXT("Shift is as the platform reported it during the modal loop"), DuringModalLoop->IsShiftDown(), Before.IsShiftDown());
			TestEqual(TEXT("Control is as the platform reported it during the modal loop"), DuringModalLoop->IsControlDown(), Before.IsControlDown());
		}
		return true;
	}
}

#endif // WITH_AUTOMATION_WORKER && PLATFORM_DESKTOP
