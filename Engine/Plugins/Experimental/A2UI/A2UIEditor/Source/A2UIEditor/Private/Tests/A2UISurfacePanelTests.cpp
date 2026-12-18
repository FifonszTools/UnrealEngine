// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UINavigation.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/ScopeExit.h"
#include "SA2UISurface.h"
#include "SA2UISurfacePanel.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Textures/SlateIcon.h"

namespace A2UISurfacePanelTestsPrivate
{

using namespace UE::A2UI;

static const TCHAR* RecordActionName = TEXT("a2ui_panel_test.record");

/** Two buttons firing the same action: one whose context leaves the key out, as a layout file's does, one naming its own key. */
static const TCHAR* LayoutText = TEXT(R"json([
	{"id":"root","component":"Column","children":["keyless","named"]},
	{"id":"keyless","component":"Button","label":"Keyless","action":{"event":{"name":"a2ui_panel_test.record","context":{"value":"typed"}}}},
	{"id":"named","component":"Button","label":"Named","action":{"event":{"name":"a2ui_panel_test.record","context":{"subject":"/other/subject"}}}}
])json");

/** A link and a button whose action navigates from a script, as a Python action calling navigate_to does. */
static const TCHAR* NavigationLayoutText = TEXT(R"json([
	{"id":"root","component":"Column","children":["link","scripted"]},
	{"id":"link","component":"Text","text":"Target","action":{"event":{"name":"navigate","context":{"path":"/a2ui_panel_test/target"}}}},
	{"id":"scripted","component":"Button","label":"Scripted","action":{"event":{"name":"a2ui_panel_test.navigate","context":{"path":"/a2ui_panel_test/scripted"}}}}
])json");

static const TCHAR* ScriptedNavigateActionName = TEXT("a2ui_panel_test.navigate");
static const FName TestFallbackName = TEXT("A2UIPanelTests");

/** A provider whose every key draws its layout, LayoutText by default, over an empty model. */
class FPanelTestProvider : public IA2UISurfaceProvider
{
public:
	explicit FPanelTestProvider(const TCHAR* InLayoutText = LayoutText)
		: Layout(InLayoutText)
	{
	}

	virtual FName GetSurfaceId() const override { return TEXT("a2ui_panel_test"); }
	virtual FString GetKeyField() const override { return TEXT("subject"); }
	virtual FText GetDisplayName() const override { return FText::GetEmpty(); }
	virtual FSlateIcon GetIcon() const override { return FSlateIcon(); }
	virtual FName GetMenuName() const override { return NAME_None; }
	virtual FName GetMenuSection() const override { return NAME_None; }
	virtual FString GetDefaultLayoutFilename() const override { return FString(); }
	virtual FString GetActionsDirectory() const override { return FString(); }
	virtual FString GetAuthoringGuideText() const override { return FString(); }
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override
	{
		return MakeValue(MakeShared<FJsonObject>());
	}
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override {}
	virtual FString DescribeActionError(const FString& ErrorText) const override { return ErrorText; }
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override { return Key; }
	virtual void RegisterComponents(FA2UICatalog& Catalog) const override {}
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override { Action(); }
	virtual bool FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const override
	{
		OutLayout.Uri = TEXT("a2ui_panel_test://layout");
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Layout);
		return FJsonSerializer::Deserialize(Reader, OutLayout.Components);
	}

private:
	const TCHAR* Layout;
};

/** Records where navigations went, answering as told. */
struct FNavigationRecord
{
	TArray<FString> Paths;
	bool bSucceed = true;

	FA2UINavigate MakeNavigator(const FString& Error = FString())
	{
		return [this, Error](const FString& Path, FString& OutError)
		{
			Paths.Add(Path);
			if (!bSucceed)
			{
				OutError = Error;
			}
			return bSucceed;
		};
	}
};

/** A native action that navigates as a script would, through NavigateTo, so it sees whatever navigator is current. */
static void RegisterScriptedNavigateAction(TArray<FString>& OutErrors)
{
	RegisterNativeAction(ScriptedNavigateActionName, [&OutErrors](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		FString Path;
		Context.TryGetStringField(TEXT("path"), Path);
		FString Error;
		if (!NavigateTo(Path, Error))
		{
			OutErrors.Add(Error);
		}
		return FString();
	});
}

} // namespace A2UISurfacePanelTestsPrivate

// -----------------------------------------------------------------------------------------------------
// An action fired in a panel runs on the key the panel shows: the panel puts it in the context when
// the layout leaves it out, and a key the layout names itself is kept.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfacePanelActionKeyTest, "System.A2UIEditor.Panel.ActionKey", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfacePanelActionKeyTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfacePanelTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the panel is not built."));
		return true;
	}

	TArray<FString> Keys;
	TArray<FString> Values;
	RegisterNativeAction(RecordActionName, [&Keys, &Values](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		FString Value;
		Context.TryGetStringField(TEXT("value"), Value);
		Keys.Add(Key);
		Values.Add(Value);
		return FString();
	});
	ON_SCOPE_EXIT
	{
		UnregisterNativeAction(RecordActionName);
	};

	const FString ShownKey = TEXT("/a2ui_panel_test/shown");
	const TSharedRef<SA2UISurfacePanel> Panel = SNew(SA2UISurfacePanel)
		.Provider(MakeShared<FPanelTestProvider>())
		.Key(ShownKey);
	const TSharedRef<SA2UISurface> Surface = Panel->GetSurface();
	if (!TestTrue(TEXT("The keyless button fires"), Surface->TriggerAction(TEXT("keyless"), FString()))
		|| !TestTrue(TEXT("The named button fires"), Surface->TriggerAction(TEXT("named"), FString())))
	{
		return false;
	}

	// The panel runs its actions on the next tick.
	FTSTicker::GetCoreTicker().Tick(0.0f);
	if (!TestEqual(TEXT("Both actions ran"), Keys.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("A context without the key runs on the shown key"), Keys[0], ShownKey);
	TestEqual(TEXT("The rest of the context is kept"), Values[0], FString(TEXT("typed")));
	TestEqual(TEXT("A key the layout names is kept"), Keys[1], FString(TEXT("/other/subject")));

	Panel->ShowKey(TEXT("/a2ui_panel_test/picked"));
	Surface->TriggerAction(TEXT("keyless"), FString());
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("After another key is picked, actions run on that one"), Keys.Num() == 3 ? Keys[2] : FString(), FString(TEXT("/a2ui_panel_test/picked")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A panel navigates through the navigator its host gave it: its link at once, and a script one of its
// actions runs while the action runs. A panel drawn nowhere, as a feature's command panel is, does too.
// The fallback navigators are not asked, and nothing is current once the actions are done.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfacePanelNavigationScopeTest, "System.A2UIEditor.Navigation.PanelScope", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfacePanelNavigationScopeTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfacePanelTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the panel is not built."));
		return true;
	}

	FNavigationRecord Panel;
	FNavigationRecord Fallback;
	TArray<FString> Errors;
	RegisterScriptedNavigateAction(Errors);
	RegisterFallbackNavigator(TestFallbackName, Fallback.MakeNavigator());
	ON_SCOPE_EXIT
	{
		UnregisterNativeAction(ScriptedNavigateActionName);
		UnregisterFallbackNavigator(TestFallbackName);
	};

	// Never put in a window, as the command panel menus and toolbar entries act through is not.
	const TSharedRef<SA2UISurfacePanel> Hidden = SNew(SA2UISurfacePanel)
		.Provider(MakeShared<FPanelTestProvider>(NavigationLayoutText))
		.Key(TEXT("/a2ui_panel_test/shown"))
		.Navigate(Panel.MakeNavigator());
	const TSharedRef<SA2UISurface> Surface = Hidden->GetSurface();

	// The navigate native action runs a tick later, as every action the panel queues does.
	TestTrue(TEXT("The link fires"), Surface->TriggerAction(TEXT("link"), FString()));
	TestEqual(TEXT("The link has not navigated before the tick"), Panel.Paths.Num(), 0);
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The link navigated through the panel's navigator"), Panel.Paths, TArray<FString>{ TEXT("/a2ui_panel_test/target") });

	TestTrue(TEXT("The scripted button fires"), Surface->TriggerAction(TEXT("scripted"), FString()));
	TestEqual(TEXT("The script has not run before the tick"), Panel.Paths.Num(), 1);
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The script navigated through the panel's navigator"), Panel.Paths, TArray<FString>{ TEXT("/a2ui_panel_test/target"), TEXT("/a2ui_panel_test/scripted") });
	TestEqual(TEXT("The script's navigation went through"), Errors.Num(), 0);
	TestEqual(TEXT("The fallback was not asked"), Fallback.Paths.Num(), 0);
	TestFalse(TEXT("No navigator is current once the actions ran"), HasCurrentNavigator());

	// Scopes nest: the innermost navigator is the one used.
	FNavigationRecord Outer;
	{
		const FA2UINavigationScope OuterScope(Outer.MakeNavigator());
		FString Error;
		TestTrue(TEXT("The outer scope navigates"), NavigateTo(TEXT("/a2ui_panel_test/outer"), Error));
	}
	TestEqual(TEXT("Only the outer navigation reached the outer navigator"), Outer.Paths, TArray<FString>{ TEXT("/a2ui_panel_test/outer") });
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Without a current navigator, NavigateTo asks the fallback navigators, as does a panel its host gave
// none, and the navigate action run outside any panel (a2ui_action's way).
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UINavigationFallbackTest, "System.A2UIEditor.Navigation.Fallback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UINavigationFallbackTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfacePanelTestsPrivate;

	FNavigationRecord Fallback;
	RegisterFallbackNavigator(TestFallbackName, Fallback.MakeNavigator());
	ON_SCOPE_EXIT
	{
		UnregisterFallbackNavigator(TestFallbackName);
	};

	TestFalse(TEXT("No navigator is current"), HasCurrentNavigator());
	FString Error;
	TestTrue(TEXT("NavigateTo goes through the fallback"), NavigateTo(TEXT("/a2ui_panel_test/fallback"), Error));
	TestTrue(TEXT("A navigation that went through has no error"), Error.IsEmpty());
	TestTrue(TEXT("The fallback got the path"), Fallback.Paths.Contains(TEXT("/a2ui_panel_test/fallback")));

	const TSharedRef<FPanelTestProvider> Provider = MakeShared<FPanelTestProvider>(NavigationLayoutText);
	FJsonObject Context;
	Context.SetStringField(TEXT("path"), TEXT("/a2ui_panel_test/unhosted"));
	FString Message;
	FString NewFieldName;
	TestTrue(TEXT("The navigate action runs outside a panel"), RunSurfaceAction(*Provider, NavigateActionName, Context, Message, NewFieldName));
	TestTrue(TEXT("Outside a panel, it goes through the fallback"), Fallback.Paths.Contains(TEXT("/a2ui_panel_test/unhosted")));

	if (FSlateApplication::IsInitialized())
	{
		const TSharedRef<SA2UISurfacePanel> Unhosted = SNew(SA2UISurfacePanel)
			.Provider(Provider)
			.Key(TEXT("/a2ui_panel_test/shown"));
		Unhosted->GetSurface()->TriggerAction(TEXT("link"), FString());
		FTSTicker::GetCoreTicker().Tick(0.0f);
		TestTrue(TEXT("A panel given no navigator navigates through the fallback"), Fallback.Paths.Contains(TEXT("/a2ui_panel_test/target")));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A navigation that fails answers false with the navigator's message and opens nothing else: the
// fallback is not asked in place of a current navigator, and an empty path is refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UINavigationFailedTest, "System.A2UIEditor.Navigation.Failed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UINavigationFailedTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfacePanelTestsPrivate;

	FNavigationRecord Fallback;
	RegisterFallbackNavigator(TestFallbackName, Fallback.MakeNavigator());
	ON_SCOPE_EXIT
	{
		UnregisterFallbackNavigator(TestFallbackName);
	};

	FNavigationRecord Failing;
	Failing.bSucceed = false;
	{
		const FA2UINavigationScope Scope(Failing.MakeNavigator(TEXT("Nothing is there.")));
		FString Error;
		TestFalse(TEXT("A failed navigation is false"), NavigateTo(TEXT("/a2ui_panel_test/nowhere"), Error));
		TestEqual(TEXT("It carries the navigator's message"), Error, FString(TEXT("Nothing is there.")));
		TestFalse(TEXT("An empty path is refused"), NavigateTo(FString(), Error));
		TestFalse(TEXT("The refusal says why"), Error.IsEmpty());
	}
	TestEqual(TEXT("The navigator was asked once"), Failing.Paths.Num(), 1);
	TestEqual(TEXT("The fallback was not asked in its place"), Fallback.Paths.Num(), 0);

	Fallback.bSucceed = false;
	FString Error;
	TestFalse(TEXT("Without a scope, a fallback that fails fails the navigation"), NavigateTo(TEXT("/a2ui_panel_test/nowhere"), Error));
	TestFalse(TEXT("With a message"), Error.IsEmpty());

	if (FSlateApplication::IsInitialized())
	{
		AddExpectedMessage(TEXT("could not navigate"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		const TSharedRef<SA2UISurfacePanel> Panel = SNew(SA2UISurfacePanel)
			.Provider(MakeShared<FPanelTestProvider>(NavigationLayoutText))
			.Key(TEXT("/a2ui_panel_test/shown"))
			.Navigate(Failing.MakeNavigator(TEXT("Nothing is there.")));
		Panel->GetSurface()->TriggerAction(TEXT("link"), FString());
		// Ticked here: the queued action would otherwise run after Failing is gone.
		FTSTicker::GetCoreTicker().Tick(0.0f);
		TestEqual(TEXT("The panel's failed link asked its navigator"), Failing.Paths.Num(), 2);
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
