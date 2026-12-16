// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

#if WITH_DEV_AUTOMATION_TESTS && SOURCE_CONTROL_WITH_SLATE

#include "Features/IModularFeatures.h"
#include "Framework/Application/SlateApplication.h"
#include "ISourceControlModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "SourceControlProviders.h"
#include "SSourceControlLogin.h"
#include "SSourceControlPicker.h"
#include "Tests/FakeSourceControlProvider.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::SourceControl::Testing::PickerTest
{
	static const FName ProviderFeatureName(TEXT("SourceControl"));

	static TSharedPtr<SWidget> FindDescendant(const TSharedRef<SWidget>& InWidget, TFunctionRef<bool(const SWidget&)> InPredicate)
	{
		if (InPredicate(*InWidget))
		{
			return InWidget;
		}

		FChildren* Children = InWidget->GetChildren();
		for (int32 ChildIndex = 0; Children && ChildIndex < Children->Num(); ++ChildIndex)
		{
			if (TSharedPtr<SWidget> Found = FindDescendant(Children->GetChildAt(ChildIndex), InPredicate))
			{
				return Found;
			}
		}
		return nullptr;
	}

	static bool IsTextBlockWithText(const SWidget& InWidget, const FString& InText)
	{
		return InWidget.GetType() == TEXT("STextBlock") && static_cast<const STextBlock&>(InWidget).GetText().ToString() == InText;
	}

	static bool PickerShows(const FString& InText)
	{
		return FindDescendant(SNew(SSourceControlPicker), [&InText](const SWidget& Widget) { return IsTextBlockWithText(Widget, InText); }).IsValid();
	}

	static FString ProviderText(const ISourceControlProvider& InProvider)
	{
		return InProvider.GetName().ToString();
	}

	static TSharedPtr<SButton> FindMenuEntry(const TSharedRef<SWidget>& InRoot, const SWidget& InComboButton, const FString& InLabel)
	{
		if (&InRoot.Get() == &InComboButton)
		{
			return nullptr;
		}

		const FName Type = InRoot->GetType();
		if ((Type == TEXT("SButton") || Type == TEXT("SMenuEntryButton"))
			&& FindDescendant(InRoot, [&InLabel](const SWidget& Child) { return IsTextBlockWithText(Child, InLabel); }).IsValid())
		{
			return StaticCastSharedRef<SButton>(InRoot);
		}

		FChildren* Children = InRoot->GetChildren();
		for (int32 ChildIndex = 0; Children && ChildIndex < Children->Num(); ++ChildIndex)
		{
			if (TSharedPtr<SButton> Found = FindMenuEntry(Children->GetChildAt(ChildIndex), InComboButton, InLabel))
			{
				return Found;
			}
		}
		return nullptr;
	}

	static bool ClickPickerMenuEntry(const FString& InLabel)
	{
		const TSharedRef<SSourceControlPicker> Picker = SNew(SSourceControlPicker);
		const TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(FVector2f(400.0f, 200.0f))[Picker];
		FSlateApplication::Get().AddWindow(Window, /*bShowImmediately=*/true);
		ON_SCOPE_EXIT
		{
			FSlateApplication::Get().DismissAllMenus();
			Window->RequestDestroyWindow();
		};

		const TSharedPtr<SComboButton> ComboButton = StaticCastSharedPtr<SComboButton>(FindDescendant(Picker, [](const SWidget& Widget) { return Widget.GetType() == TEXT("SComboButton"); }));
		if (!ComboButton.IsValid())
		{
			return false;
		}
		ComboButton->SetIsOpen(true, /*bFocusMenu=*/false);

		const TSharedPtr<SWindow> MenuWindow = ComboButton->GetMenuWindow();
		const TSharedPtr<SButton> Entry = MenuWindow.IsValid() ? FindMenuEntry(MenuWindow.ToSharedRef(), *ComboButton, InLabel) : nullptr;
		if (!Entry.IsValid())
		{
			return false;
		}
		Entry->SimulateClick();
		return true;
	}

	class FProxyKeptInstalled
	{
	public:
		FProxyKeptInstalled()
			: SourceControlModule(ISourceControlModule::Get())
		{
			IModularFeatures::Get().RegisterModularFeature(ProviderFeatureName, &Proxy);
			KeepProxyInstalledHandle = SourceControlModule.RegisterProviderChanged(FSourceControlProviderChanged::FDelegate::CreateRaw(this, &FProxyKeptInstalled::KeepProxyInstalled));
			SourceControlModule.SetProvider(Proxy.GetName());
		}

		~FProxyKeptInstalled()
		{
			StopKeepingProxyInstalled();
			SourceControlModule.SetProvider(GetChosenCandidate().GetName());
			UnregisterProxy();
		}

		FFakeSourceControlProvider& GetChosenCandidate() { return ScopedFake.GetFake(); }
		FFakeSourceControlProvider& GetProxy() { return Proxy; }

		void StopKeepingProxyInstalled()
		{
			if (KeepProxyInstalledHandle.IsValid())
			{
				SourceControlModule.UnregisterProviderChanged(KeepProxyInstalledHandle);
				KeepProxyInstalledHandle.Reset();
			}
		}

		void UnregisterProxy()
		{
			if (bProxyRegistered)
			{
				IModularFeatures::Get().UnregisterModularFeature(ProviderFeatureName, &Proxy);
				bProxyRegistered = false;
			}
		}

	private:
		void KeepProxyInstalled(ISourceControlProvider& OldProvider, ISourceControlProvider& NewProvider)
		{
			if (&NewProvider != &Proxy)
			{
				SourceControlModule.SetProvider(Proxy.GetName());
			}
		}

		ISourceControlModule& SourceControlModule;
		FScopedFakeSourceControl ScopedFake;
		FFakeSourceControlProvider Proxy;
		FDelegateHandle KeepProxyInstalledHandle;
		bool bProxyRegistered = true;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerShowsChosenProviderTest, "Editor.SourceControl.Picker.ShowsChosenProviderWhileAProxyIsInstalledInItsPlace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerShowsChosenProviderTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	FProxyKeptInstalled Fixture;
	ISourceControlModule::Get().SetProvider(Fixture.GetChosenCandidate().GetName());

	if (TestTrue(TEXT("The proxy is installed in place of the chosen provider"), &ISourceControlModule::Get().GetProvider() == &Fixture.GetProxy()))
	{
		TestTrue(TEXT("The picker shows the chosen provider"), PickerShows(ProviderText(Fixture.GetChosenCandidate())));
		TestFalse(TEXT("The picker doesn't show the proxy"), PickerShows(ProviderText(Fixture.GetProxy())));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerShowsProxyBeforeAnyChoiceTest, "Editor.SourceControl.Picker.ShowsTheProxyWhileNoProviderWasChosenInItsPlace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerShowsProxyBeforeAnyChoiceTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	FProxyKeptInstalled Fixture;

	TestTrue(TEXT("The picker shows the proxy"), PickerShows(ProviderText(Fixture.GetProxy())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerRepickChosenProviderTest, "Editor.SourceControl.Picker.PickingTheChosenProviderAgainChangesNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerRepickChosenProviderTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	FProxyKeptInstalled Fixture;
	SourceControlModule.SetProvider(Fixture.GetChosenCandidate().GetName());

	int32 ConfirmationRequests = 0;
	FSourceControlProviderChanging& ProviderChanging = SourceControlModule.GetSourceControlProviderChanging();
	const FSourceControlProviderChanging PreviousProviderChanging = ProviderChanging;
	ProviderChanging.BindLambda([&ConfirmationRequests]() { ++ConfirmationRequests; return true; });
	int32 ProviderChanges = 0;
	const FDelegateHandle CountProviderChangesHandle = SourceControlModule.RegisterProviderChanged(FSourceControlProviderChanged::FDelegate::CreateLambda(
		[&ProviderChanges](ISourceControlProvider&, ISourceControlProvider&) { ++ProviderChanges; }));
	ON_SCOPE_EXIT
	{
		SourceControlModule.UnregisterProviderChanged(CountProviderChangesHandle);
		SourceControlModule.GetSourceControlProviderChanging() = PreviousProviderChanging;
	};

	if (TestTrue(TEXT("The picker menu lists the chosen provider"), ClickPickerMenuEntry(ProviderText(Fixture.GetChosenCandidate()))))
	{
		TestEqual(TEXT("Picking the chosen provider again asks for no confirmation"), ConfirmationRequests, 0);
		TestEqual(TEXT("and changes no provider"), ProviderChanges, 0);
	}

	if (TestTrue(TEXT("The picker menu lists the proxy"), ClickPickerMenuEntry(ProviderText(Fixture.GetProxy()))))
	{
		TestEqual(TEXT("Picking the proxy asks for confirmation once"), ConfirmationRequests, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerChoosingProxyTest, "Editor.SourceControl.Picker.ShowsTheProxyOnceTheProxyIsChosen",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerChoosingProxyTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	FProxyKeptInstalled Fixture;
	SourceControlModule.SetProvider(Fixture.GetChosenCandidate().GetName());
	SourceControlModule.SetProvider(Fixture.GetProxy().GetName());

	TestTrue(TEXT("The picker shows the proxy"), PickerShows(ProviderText(Fixture.GetProxy())));
	TestFalse(TEXT("The picker doesn't show the provider chosen before"), PickerShows(ProviderText(Fixture.GetChosenCandidate())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerProxyReinstalledWithoutListenerTest, "Editor.SourceControl.Picker.ShowsTheProxyWhenItIsSetAgainWithoutAListener",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerProxyReinstalledWithoutListenerTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	FProxyKeptInstalled Fixture;
	SourceControlModule.SetProvider(Fixture.GetChosenCandidate().GetName());
	Fixture.StopKeepingProxyInstalled();
	SourceControlModule.SetProvider(Fixture.GetChosenCandidate().GetName());
	SourceControlModule.SetProvider(Fixture.GetProxy().GetName());

	TestTrue(TEXT("The picker shows the proxy"), PickerShows(ProviderText(Fixture.GetProxy())));
	TestFalse(TEXT("The picker doesn't show the provider chosen before"), PickerShows(ProviderText(Fixture.GetChosenCandidate())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlPickerProxyUnregisteredTest, "Editor.SourceControl.Picker.ShowsTheCurrentProviderOnceTheProxyIsUnregistered",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlPickerProxyUnregisteredTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	FProxyKeptInstalled Fixture;
	SourceControlModule.SetProvider(Fixture.GetChosenCandidate().GetName());
	Fixture.StopKeepingProxyInstalled();
	Fixture.UnregisterProxy();

	if (TestEqual(TEXT("Unregistering the current proxy disables revision control"), SourceControlModule.GetProvider().GetName(), FName(SourceControlProviders::GetDefaultProviderName())))
	{
		TestFalse(TEXT("The picker doesn't show the provider chosen before"), PickerShows(ProviderText(Fixture.GetChosenCandidate())));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlLoginNoneChosenUnderProxyTest, "Editor.SourceControl.Login.ShowsRevisionControlDisabledWhenNoneIsChosenWhileAProxyIsInstalled",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlLoginNoneChosenUnderProxyTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing::PickerTest;

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	FProxyKeptInstalled Fixture;
	SourceControlModule.SetProvider(SourceControlProviders::GetDefaultProviderName());

	if (TestTrue(TEXT("The proxy is installed in place of None"), &SourceControlModule.GetProvider() == &Fixture.GetProxy()))
	{
		const TSharedRef<SSourceControlLogin> Login = SNew(SSourceControlLogin);
		Login->SlatePrepass(1.0f);
		const TSharedPtr<SWidget> DisabledText = FindDescendant(Login, [](const SWidget& Widget)
		{
			return Widget.GetType() == TEXT("STextBlock") && static_cast<const STextBlock&>(Widget).GetText().ToString().StartsWith(TEXT("Revision control is currently disabled."));
		});
		if (TestTrue(TEXT("The login dialog has the revision control disabled text"), DisabledText.IsValid()))
		{
			TestTrue(TEXT("and shows it"), DisabledText->GetVisibility().IsVisible());
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && SOURCE_CONTROL_WITH_SLATE
