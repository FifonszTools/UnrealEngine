// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UISurfaceProvider.h"
#include "A2UISurfaceWidget.h"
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

namespace A2UISurfaceWidgetTestsPrivate
{

using namespace UE::A2UI;

static const FName SurfaceId("a2ui_widget_test");
static const TCHAR* ShownKey = TEXT("/a2ui_widget_test/shown");
static const TCHAR* OtherKey = TEXT("/a2ui_widget_test/other");
static const TCHAR* RefusedKey = TEXT("/a2ui_widget_test/refused");
static const TCHAR* Refusal = TEXT("Not a subject of the test surface.");
static const TCHAR* PickedPath = TEXT("/ui/picked");

static const TCHAR* ReleaseActionName = TEXT("a2ui_widget_test.release");

/** A message line, a button that shows OtherKey, a button that closes and a button that runs ReleaseActionName; and a second root drawing the message line alone. */
static const TCHAR* LayoutText = TEXT(R"json([
	{"id":"root","component":"Column","children":["message","show","close","release"]},
	{"id":"narrow","component":"Column","children":["message"]},
	{"id":"release","component":"Button","label":"Release","action":{"event":{"name":"a2ui_widget_test.release","context":{}}}},
	{"id":"message","component":"Text","text":{"path":"/message"}},
	{"id":"show","component":"Button","label":"Show","action":{"event":{"name":"show","context":{"subject":"/a2ui_widget_test/other"}}}},
	{"id":"close","component":"Button","label":"Close","action":{"event":{"name":"close","context":{}}}}
])json");

/** Every key but RefusedKey gets a model naming it, with nothing picked. */
class FWidgetTestProvider : public IA2UISurfaceProvider
{
public:
	virtual FName GetSurfaceId() const override { return SurfaceId; }
	virtual FString GetKeyField() const override { return TEXT("subject"); }
	virtual FText GetDisplayName() const override { return FText::GetEmpty(); }
	virtual FSlateIcon GetIcon() const override { return FSlateIcon(); }
	virtual FName GetMenuName() const override { return TEXT("A2UISurfaceWidgetTest.Menu"); }
	virtual FName GetMenuSection() const override { return TEXT("Test"); }
	virtual FString GetDefaultLayoutFilename() const override { return FString(); }
	virtual FString GetActionsDirectory() const override { return FString(); }
	virtual FString GetAuthoringGuideText() const override { return FString(); }
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override
	{
		if (Key == RefusedKey)
		{
			return MakeError(FString(Refusal));
		}

		const TSharedRef<FJsonObject> Ui = MakeShared<FJsonObject>();
		Ui->SetStringField(TEXT("picked"), FString());
		const TSharedRef<FJsonObject> DataModel = MakeShared<FJsonObject>();
		DataModel->SetStringField(TEXT("subject"), Key);
		DataModel->SetObjectField(TEXT("ui"), Ui);
		return MakeValue(DataModel);
	}
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override {}
	virtual FString DescribeActionError(const FString& ErrorText) const override { return ErrorText; }
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override { return Key; }
	virtual void RegisterComponents(FA2UICatalog& Catalog) const override {}
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override { Action(); }
	virtual bool FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const override
	{
		OutLayout.Uri = TEXT("a2ui_widget_test://layout");
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(LayoutText);
		return FJsonSerializer::Deserialize(Reader, OutLayout.Components);
	}
};

static FString ModelString(const IA2UISurfaceWidget& Widget, const FString& Path)
{
	const TSharedPtr<const FJsonValue> Value = Widget.FindModelValue(Path);
	FString Text;
	return Value.IsValid() && Value->TryGetString(Text) ? Text : FString();
}

/** Clicks a button of the layout: the widget MakeSurfaceWidget returns is the panel. */
static bool Click(IA2UISurfaceWidget& Widget, const TCHAR* ComponentId)
{
	return StaticCastSharedRef<SA2UISurfacePanel>(Widget.AsWidget())->GetSurface()->TriggerAction(ComponentId, FString());
}

} // namespace A2UISurfaceWidgetTestsPrivate

// -----------------------------------------------------------------------------------------------------
// MakeSurfaceWidget, the widget a host other than the surface's window embeds: it draws a registered
// surface for a key, from the root the host names when the layout has it, a value the host writes under
// /ui stays in the data model across a refresh, an unknown surface id gives no widget, and a key the
// provider refuses gives a widget drawing the error.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfaceWidgetMakeTest, "System.A2UIEditor.Widget.Make", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfaceWidgetMakeTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfaceWidgetTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget is not built."));
		return true;
	}

	FA2UISurfaceWidgetArgs Args;
	Args.SurfaceId = SurfaceId;
	Args.Key = ShownKey;
	TestNull(TEXT("A surface id with no provider gives no widget"), MakeSurfaceWidget(Args).Get());

	RegisterSurfaceProvider(MakeShared<FWidgetTestProvider>());
	ON_SCOPE_EXIT
	{
		UnregisterSurfaceProvider(SurfaceId);
	};

	const TSharedPtr<IA2UISurfaceWidget> Widget = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("A registered surface gives a widget"), Widget.Get()))
	{
		return false;
	}
	TestEqual(TEXT("It shows the key it was made with"), Widget->GetShownKey(), FString(ShownKey));
	TestEqual(TEXT("Its data model is the provider's for that key"), ModelString(*Widget, TEXT("/subject")), FString(ShownKey));
	TestTrue(TEXT("The layout is drawn"), StaticCastSharedRef<SA2UISurfacePanel>(Widget->AsWidget())->GetSurface()->FindBuiltWidget(TEXT("message"), FString()).IsValid());

	TestEqual(TEXT("Nothing is picked at first"), ModelString(*Widget, PickedPath), FString());
	TestTrue(TEXT("The host writes a value under /ui"), Widget->SetModelValue(PickedPath, MakeShared<FJsonValueString>(TEXT("row"))));
	TestEqual(TEXT("The value is in the data model"), ModelString(*Widget, PickedPath), FString(TEXT("row")));
	TestFalse(TEXT("A path outside /ui is not the host's to write"), Widget->SetModelValue(TEXT("/subject"), MakeShared<FJsonValueString>(TEXT("/elsewhere"))));
	TestEqual(TEXT("The provider's data is as it was"), ModelString(*Widget, TEXT("/subject")), FString(ShownKey));

	const int32 BuildCount = GetDataModelBuildCount(SurfaceId, ShownKey);
	NotifyKeysChanged({ FString(ShownKey) });
	// The widget refreshes on the next tick.
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The widget refreshed from the provider"), GetDataModelBuildCount(SurfaceId, ShownKey), BuildCount + 1);
	TestEqual(TEXT("The value outlives the refresh"), ModelString(*Widget, PickedPath), FString(TEXT("row")));

	const auto IsBuilt = [](const TSharedPtr<IA2UISurfaceWidget>& Made, const TCHAR* ComponentId)
	{
		return Made.IsValid() && StaticCastSharedRef<SA2UISurfacePanel>(Made->AsWidget())->GetSurface()->FindBuiltWidget(ComponentId, FString()).IsValid();
	};
	TestTrue(TEXT("Without a root named, the layout's root is drawn"), IsBuilt(Widget, TEXT("show")));

	Args.RootComponentId = TEXT("narrow");
	const TSharedPtr<IA2UISurfaceWidget> Narrow = MakeSurfaceWidget(Args);
	TestTrue(TEXT("A root the host names is drawn"), IsBuilt(Narrow, TEXT("message")));
	TestFalse(TEXT("In place of the layout's root"), IsBuilt(Narrow, TEXT("show")));

	Args.RootComponentId = TEXT("not_in_the_layout");
	TestTrue(TEXT("A root the layout lacks draws the layout's root"), IsBuilt(MakeSurfaceWidget(Args), TEXT("show")));
	Args.RootComponentId = FString();

	Args.Key = RefusedKey;
	const TSharedPtr<IA2UISurfaceWidget> Refused = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("A key the provider refuses still gives a widget"), Refused.Get()))
	{
		return false;
	}
	TestEqual(TEXT("It shows the refused key"), Refused->GetShownKey(), FString(RefusedKey));
	TestEqual(TEXT("Its data model names the key"), ModelString(*Refused, TEXT("/subject")), FString(RefusedKey));
	TestEqual(TEXT("Its message is the provider's error"), ModelString(*Refused, TEXT("/message")), FString(Refusal));

	Args.Key = FString();
	const TSharedPtr<IA2UISurfaceWidget> Keyless = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("No key still gives a widget"), Keyless.Get()))
	{
		return false;
	}
	TestTrue(TEXT("It draws the layout over no data"), StaticCastSharedRef<SA2UISurfacePanel>(Keyless->AsWidget())->GetSurface()->FindBuiltWidget(TEXT("message"), FString()).IsValid());
	TestEqual(TEXT("Its provider was not asked for a model"), GetDataModelBuildCount(SurfaceId, FString()), 0);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The two actions a renderer handles itself, in an embedded widget: show asks the host that bound it and
// leaves the widget on its key, and moves the widget itself for a host that did not; close only asks the
// host, and does nothing for a host that did not bind it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfaceWidgetShowCloseTest, "System.A2UIEditor.Widget.ShowAndClose", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfaceWidgetShowCloseTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfaceWidgetTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget is not built."));
		return true;
	}

	RegisterSurfaceProvider(MakeShared<FWidgetTestProvider>());
	ON_SCOPE_EXIT
	{
		UnregisterSurfaceProvider(SurfaceId);
	};

	TArray<FString> PickedKeys;
	int32 CloseRequestCount = 0;
	FA2UISurfaceWidgetArgs Args;
	Args.SurfaceId = SurfaceId;
	Args.Key = ShownKey;
	Args.OnKeyPicked = FOnA2UIKeyPicked::CreateLambda([&PickedKeys](const FString& Key)
	{
		PickedKeys.Add(Key);
	});
	Args.OnCloseRequested = FSimpleDelegate::CreateLambda([&CloseRequestCount]()
	{
		++CloseRequestCount;
	});

	const TSharedPtr<IA2UISurfaceWidget> Widget = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("The widget is made"), Widget.Get()))
	{
		return false;
	}
	Widget->SetModelValue(PickedPath, MakeShared<FJsonValueString>(TEXT("row")));

	TestTrue(TEXT("The close button fires"), Click(*Widget, TEXT("close")));
	TestEqual(TEXT("Close asks the host"), CloseRequestCount, 1);
	TestEqual(TEXT("Close leaves the key shown"), Widget->GetShownKey(), FString(ShownKey));
	TestEqual(TEXT("Close leaves the widget's own state"), ModelString(*Widget, PickedPath), FString(TEXT("row")));

	TestTrue(TEXT("The show button fires"), Click(*Widget, TEXT("show")));
	if (TestEqual(TEXT("Show asks the host that bound it, once"), PickedKeys.Num(), 1))
	{
		TestEqual(TEXT("With the picked key"), PickedKeys[0], FString(OtherKey));
	}
	TestEqual(TEXT("The widget stays on its key: the host took the action over"), Widget->GetShownKey(), FString(ShownKey));
	TestEqual(TEXT("Its data model is still its key's"), ModelString(*Widget, TEXT("/subject")), FString(ShownKey));
	TestEqual(TEXT("And its own state is kept"), ModelString(*Widget, PickedPath), FString(TEXT("row")));

	Args.OnKeyPicked.Unbind();
	Args.OnCloseRequested.Unbind();
	const TSharedPtr<IA2UISurfaceWidget> Unbound = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("A widget is made for a host that binds neither"), Unbound.Get()))
	{
		return false;
	}
	TestTrue(TEXT("Its close button fires"), Click(*Unbound, TEXT("close")));
	TestEqual(TEXT("Close does nothing: the key stays shown"), Unbound->GetShownKey(), FString(ShownKey));
	TestTrue(TEXT("And the layout stays drawn"), StaticCastSharedRef<SA2UISurfacePanel>(Unbound->AsWidget())->GetSurface()->FindBuiltWidget(TEXT("close"), FString()).IsValid());
	Unbound->SetModelValue(PickedPath, MakeShared<FJsonValueString>(TEXT("row")));
	TestTrue(TEXT("Its show button fires"), Click(*Unbound, TEXT("show")));
	TestEqual(TEXT("With no host to ask, show moves the widget to the picked key"), Unbound->GetShownKey(), FString(OtherKey));
	TestEqual(TEXT("The data model is the picked key's"), ModelString(*Unbound, TEXT("/subject")), FString(OtherKey));
	TestEqual(TEXT("The state kept for the earlier key is dropped"), ModelString(*Unbound, PickedPath), FString());
	TestEqual(TEXT("The host bound to the first widget heard nothing more"), PickedKeys.Num(), 1);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An action may make the host let go of the widget while it runs, as removing the subject a view is
// keyed by does: the widget lives until the action it started has been answered.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfaceWidgetReleasedInActionTest, "System.A2UIEditor.Widget.ReleasedInAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfaceWidgetReleasedInActionTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfaceWidgetTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget is not built."));
		return true;
	}

	RegisterSurfaceProvider(MakeShared<FWidgetTestProvider>());
	ON_SCOPE_EXIT
	{
		UnregisterSurfaceProvider(SurfaceId);
	};

	FA2UISurfaceWidgetArgs Args;
	Args.SurfaceId = SurfaceId;
	Args.Key = ShownKey;
	TSharedPtr<IA2UISurfaceWidget> Widget = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("The widget is made"), Widget.Get()))
	{
		return false;
	}
	const TWeakPtr<SWidget> WeakWidget = Widget->AsWidget();

	int32 RunCount = 0;
	RegisterNativeAction(ReleaseActionName, [&Widget, &RunCount](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		++RunCount;
		Widget.Reset();
		return FString(TEXT("Released."));
	});
	ON_SCOPE_EXIT
	{
		UnregisterNativeAction(ReleaseActionName);
	};

	TestTrue(TEXT("The release button fires"), Click(*Widget, TEXT("release")));
	// The widget runs its actions on the next tick.
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The action ran"), RunCount, 1);
	TestNull(TEXT("The host let go of the widget in the action"), Widget.Get());
	TestFalse(TEXT("The widget is gone once the action has been answered"), WeakWidget.IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An action queued on a widget that its host drops before the action runs, as when the click that
// commits an edit also makes the host show another subject: the action still runs, and the widget is
// gone once it has.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfaceWidgetReleasedBeforeActionTest, "System.A2UIEditor.Widget.ReleasedBeforeAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfaceWidgetReleasedBeforeActionTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfaceWidgetTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget is not built."));
		return true;
	}

	RegisterSurfaceProvider(MakeShared<FWidgetTestProvider>());
	ON_SCOPE_EXIT
	{
		UnregisterSurfaceProvider(SurfaceId);
	};

	FA2UISurfaceWidgetArgs Args;
	Args.SurfaceId = SurfaceId;
	Args.Key = ShownKey;
	TSharedPtr<IA2UISurfaceWidget> Widget = MakeSurfaceWidget(Args);
	if (!TestNotNull(TEXT("The widget is made"), Widget.Get()))
	{
		return false;
	}
	const TWeakPtr<SWidget> WeakWidget = Widget->AsWidget();

	int32 RunCount = 0;
	RegisterNativeAction(ReleaseActionName, [&RunCount](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		++RunCount;
		return FString(TEXT("Ran."));
	});
	ON_SCOPE_EXIT
	{
		UnregisterNativeAction(ReleaseActionName);
	};

	TestTrue(TEXT("The button fires"), Click(*Widget, TEXT("release")));
	Widget.Reset();
	TestEqual(TEXT("The action has not run yet"), RunCount, 0);
	TestTrue(TEXT("The widget its host let go of lives on for its queued action"), WeakWidget.IsValid());

	// The widget runs its actions on the next tick.
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The action ran"), RunCount, 1);
	TestFalse(TEXT("The widget is gone once the action has been answered"), WeakWidget.IsValid());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
