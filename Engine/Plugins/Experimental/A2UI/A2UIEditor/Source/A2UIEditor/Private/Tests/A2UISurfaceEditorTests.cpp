// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UIDataModel.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/ScopeExit.h"
#include "SA2UISurface.h"
#include "SA2UISurfaceEditor.h"
#include "SA2UISurfacePanel.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Textures/SlateIcon.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"

namespace A2UISurfaceEditorTestsPrivate
{

using namespace UE::A2UI;

static const TCHAR* RefuseActionName = TEXT("a2ui_editor_test.refuse");
static const TCHAR* Refusal = TEXT("Refused for the test.");

/** The message line in the header, the button that is refused in the one tab: two panels of one window. */
static const TCHAR* LayoutText = TEXT(R"json([
	{"id":"root","component":"Column","children":["header","body"]},
	{"id":"header","component":"Column","children":["message"]},
	{"id":"message","component":"Text","text":{"path":"/message"}},
	{"id":"tabs","component":"Tabs","tabs":[{"title":"Body","child":"body"}]},
	{"id":"body","component":"Button","label":"Refuse","action":{"event":{"name":"a2ui_editor_test.refuse","context":{}}}}
])json");

class FEditorTestProvider : public IA2UISurfaceProvider
{
public:
	virtual FName GetSurfaceId() const override { return TEXT("a2ui_editor_test"); }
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
		OutLayout.Uri = TEXT("a2ui_editor_test://layout");
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(LayoutText);
		return FJsonSerializer::Deserialize(Reader, OutLayout.Components);
	}
};

static void CollectPanels(const TSharedRef<SWidget>& Widget, TArray<TSharedRef<SA2UISurfacePanel>>& OutPanels)
{
	if (Widget->GetType() == TEXT("SA2UISurfacePanel"))
	{
		OutPanels.Add(StaticCastSharedRef<SA2UISurfacePanel>(Widget));
	}
	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		CollectPanels(Children->GetChildAt(Index), OutPanels);
	}
}

/** The panel that built ComponentId: each panel of the window draws its own part of the one layout. */
static TSharedPtr<SA2UISurfacePanel> FindPanelDrawing(const TArray<TSharedRef<SA2UISurfacePanel>>& Panels, const FString& ComponentId)
{
	for (const TSharedRef<SA2UISurfacePanel>& Panel : Panels)
	{
		for (const SA2UISurface::FBuiltComponent& Built : Panel->GetSurface()->GetBuiltComponents())
		{
			if (Built.Id == ComponentId)
			{
				return Panel;
			}
		}
	}
	return nullptr;
}

static FString ModelString(const SA2UISurfacePanel& Panel, const FString& Path)
{
	const TSharedPtr<FJsonValue> Value = Panel.GetSurface()->GetModel()->Resolve(Path);
	FString Text;
	return Value.IsValid() && Value->TryGetString(Text) ? Text : FString();
}

} // namespace A2UISurfaceEditorTestsPrivate

// -----------------------------------------------------------------------------------------------------
// An action refused in one panel of a surface window shows its message in every panel of the window: the
// message line is drawn by the header, the buttons by the tabs.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISurfaceEditorActionMessageTest, "System.A2UIEditor.Editor.ActionMessage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISurfaceEditorActionMessageTest::RunTest(const FString& Parameters)
{
	using namespace A2UISurfaceEditorTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the window is not built."));
		return true;
	}

	RegisterNativeAction(RefuseActionName, [](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		return FString(Refusal);
	});
	ON_SCOPE_EXIT
	{
		UnregisterNativeAction(RefuseActionName);
	};

	const TSharedRef<SDockTab> MajorTab = SNew(SDockTab).TabRole(ETabRole::MajorTab);
	const TSharedRef<SA2UISurfaceEditor> Editor = SNew(SA2UISurfaceEditor, MajorTab, TSharedPtr<SWindow>())
		.Provider(MakeShared<FEditorTestProvider>())
		.Key(TEXT("/a2ui_editor_test/shown"));

	TArray<TSharedRef<SA2UISurfacePanel>> Panels;
	CollectPanels(Editor, Panels);
	const TSharedPtr<SA2UISurfacePanel> Header = FindPanelDrawing(Panels, TEXT("message"));
	const TSharedPtr<SA2UISurfacePanel> Body = FindPanelDrawing(Panels, TEXT("body"));
	if (!TestNotNull(TEXT("The header panel draws the message line"), Header.Get()) || !TestNotNull(TEXT("A tab panel draws the button"), Body.Get())
		|| !TestTrue(TEXT("They are two panels"), Header != Body))
	{
		return false;
	}

	if (!TestTrue(TEXT("The button fires"), Body->GetSurface()->TriggerAction(TEXT("body"), FString())))
	{
		return false;
	}
	// The panel runs its actions on the next tick.
	FTSTicker::GetCoreTicker().Tick(0.0f);

	TestEqual(TEXT("The header shows the refusal of the tab's button"), ModelString(*Header, TEXT("/message")), FString(Refusal));
	TestEqual(TEXT("The tab that ran it has it too"), ModelString(*Body, TEXT("/message")), FString(Refusal));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
