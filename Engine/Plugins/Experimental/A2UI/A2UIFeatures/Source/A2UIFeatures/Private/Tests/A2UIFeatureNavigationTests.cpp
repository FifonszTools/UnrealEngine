// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UIFeatureFactory.h"
#include "A2UIFeatureRegistry.h"
#include "A2UIFeatures.h"
#include "A2UINavigation.h"
#include "A2UISurfaceProvider.h"
#include "DataStorage/Features.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "SA2UISurface.h"
#include "SA2UISurfacePanel.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "TedsFeatureOrchestrator.h"
#include "TedsFeatureOrchestratorMenus.h"
#include "TedsFeatureOrchestratorSpaces.h"
#include "TedsFeatureOrchestratorTabs.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextController.h"
#include "Textures/SlateIcon.h"

namespace A2UIFeatureNavigationTestsPrivate
{

using namespace UE::Editor::DataStorage;
using namespace UE::Editor::DataStorage::FeatureOrchestrator;
namespace Navigation = UE::Editor::DataStorage::NavigationContext;

static const FName SurfaceId = TEXT("a2ui_feature_navigation_test");
static const FName TargetTableName = TEXT("A2UIFeatureNavigationTest.Targets");
static const FName TestFallbackName = TEXT("A2UIFeatureNavigationTests");

/** The surface the test feature is of: every key over an empty model; the feature's components are its own. */
class FTestProvider : public UE::A2UI::IA2UISurfaceProvider
{
public:
	virtual FName GetSurfaceId() const override { return SurfaceId; }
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
	virtual void RegisterComponents(UE::A2UI::FA2UICatalog& Catalog) const override {}
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override { Action(); }
	virtual bool FindKeyLayout(const FString& Key, UE::A2UI::FA2UIKeyLayout& OutLayout) const override { return false; }
};

class FNullSignalRegistry : public IContextSignalRegistry
{
public:
	virtual TSharedPtr<IContextSignal> FindContextSignal(UClass* TypeKey) const override { return nullptr; }
	virtual void AddContextSignal(UClass* TypeKey, const TSharedRef<IContextSignal>& Signal) override {}
};

/** An orchestrator pane as a feature sees it: its rows, and what it is given, kept for the test to build and fire. */
class FTestFeatureContext : public IFeatureContext
{
public:
	ICoreProvider* Storage = nullptr;
	RowHandle ScopeRow = InvalidRowHandle;
	RowHandle TargetRow = InvalidRowHandle;
	TArray<FTabRegistration> Tabs;
	TArray<FName> Contributions;
	mutable FNullSignalRegistry Signals;

	virtual ICoreProvider* GetStorage() const override { return Storage; }
	virtual RowHandle GetContextRow() const override { return ScopeRow; }
	virtual RowHandle GetTargetRow() const override { return TargetRow; }
	virtual void AddContextObject(UObject* InObject) override {}
	virtual bool RemoveContextObject(UObject* InObject) override { return false; }
	virtual void RegisterTab(FTabRegistration Registration) override { Tabs.Add(MoveTemp(Registration)); }
	virtual void UnregisterTab(FName TabId) override {}
	virtual void OpenTab(FName TabId) override {}
	virtual void CloseTab(FName TabId) override {}
	virtual bool IsTabOpen(FName TabId) const override { return false; }
	virtual RowHandle GetScopeRow() const override { return ScopeRow; }
	virtual void RegisterFeatureSpace(FFeatureSpaceDefinition Definition) override {}
	virtual void UnregisterFeatureSpace(FName SpaceId, EFeatureSpaceLocation Location) override {}
	virtual void RegisterMenuContribution(FMenuContribution Contribution) override { Contributions.Add(Contribution.ContributionId); }
	virtual void UnregisterMenuContribution(FName ContributionId) override {}
	virtual IContextSignalRegistry& GetSignalRegistry() const override { return Signals; }
};

/**
 * A navigation context viewing target A, a pane's scope under that view with the feature's host scope on it, and a
 * target B a link goes to. Each run has paths of its own: navigation maps targets by path across the editor.
 */
struct FNavigationFixture
{
	ICoreProvider* Storage = nullptr;
	RowHandle ContextRow = InvalidRowHandle;
	RowHandle TargetA = InvalidRowHandle;
	RowHandle TargetB = InvalidRowHandle;
	RowHandle PaneScope = InvalidRowHandle;
	RowHandle LoneScope = InvalidRowHandle;
	FString PathA;
	FString PathB;
	FString UnknownPath;

	bool SetUp(FAutomationTestBase& Test)
	{
		Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Test.TestNotNull(TEXT("The editor data storage is available"), Storage))
		{
			return false;
		}

		TableHandle TargetTable = Storage->FindTable(TargetTableName);
		if (TargetTable == InvalidTableHandle)
		{
			TargetTable = Storage->RegisterTable({ FNavigationPathColumn::StaticStruct() }, TargetTableName);
		}
		const TableHandle ContextTable = Storage->FindTable(Navigation::NavigationContextTableName);
		if (!Test.TestTrue(TEXT("The navigation tables are registered"), TargetTable != InvalidTableHandle && ContextTable != InvalidTableHandle))
		{
			return false;
		}

		const FString Run = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		PathA = FString::Printf(TEXT("/A2UIFeatureNavigationTest/%s/A"), *Run);
		PathB = FString::Printf(TEXT("/A2UIFeatureNavigationTest/%s/B"), *Run);
		UnknownPath = FString::Printf(TEXT("/A2UIFeatureNavigationTest/%s/Nowhere"), *Run);
		TargetA = Storage->AddRow(TargetTable);
		TargetB = Storage->AddRow(TargetTable);
		Navigation::IncorporateTarget(Storage, TargetA, Navigation::GetPathInfo(PathA));
		Navigation::IncorporateTarget(Storage, TargetB, Navigation::GetPathInfo(PathB));

		ContextRow = Storage->AddRow(ContextTable);
		ShowA();
		const RowHandle ViewRow = Navigation::GetViewRelationshipRowForTarget(Storage, ContextRow, TargetA);
		PaneScope = Storage->AddScopeRow(TEXT("A2UI feature navigation test pane"), ViewRow);
		LoneScope = Storage->AddScopeRow(TEXT("A2UI feature navigation test, no view"));
		return Test.TestTrue(TEXT("The fixture's rows are made"), Storage->IsRowAvailable(ContextRow) && Storage->IsRowAvailable(ViewRow)
			&& Storage->IsRowAvailable(PaneScope) && Storage->IsRowAvailable(TargetA) && Storage->IsRowAvailable(TargetB));
	}

	void TearDown()
	{
		if (!Storage)
		{
			return;
		}
		for (const RowHandle Row : { PaneScope, LoneScope, ContextRow })
		{
			if (Storage->IsRowAvailable(Row))
			{
				Storage->RemoveRow(Row);
			}
		}
		for (const RowHandle Row : { TargetA, TargetB })
		{
			if (Storage->IsRowAvailable(Row))
			{
				Navigation::DropTarget(Storage, Row);
				Storage->RemoveRow(Row);
			}
		}
	}

	void ShowA() const
	{
		Navigation::FNavigationController(Storage, ContextRow).NavigateTo({ .TargetRow = TargetA, .ScopeBehavior = Navigation::EScopeBehavior::Replace });
	}

	RowHandle GetCurrentTarget() const
	{
		const FNavigationViewScopeColumn* Scope = Navigation::FNavigationController(Storage, ContextRow).GetCurrentViewScope();
		return Scope ? RowHandle(Scope->CurrentTarget) : InvalidRowHandle;
	}

	RowHandle GetCurrentViewScope() const
	{
		return Navigation::FNavigationController(Storage, ContextRow).GetCurrentViewScopeRow();
	}
};

} // namespace A2UIFeatureNavigationTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The panels a feature gives a pane navigate the navigation context the pane is a view of: a tab's
// link, and the never-shown command panel its menus and toolbar entries act through, alike.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIFeatureNavigationPanelsTest, "System.A2UIFeatures.Navigation.Panels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIFeatureNavigationPanelsTest::RunTest(const FString& Parameters)
{
	using namespace A2UIFeatureNavigationTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the panels are not built."));
		return true;
	}

	FNavigationFixture Fixture;
	ON_SCOPE_EXIT
	{
		Fixture.TearDown();
	};
	if (!Fixture.SetUp(*this))
	{
		return false;
	}

	const FString Navigate = FString::Printf(TEXT(R"json({"event":{"name":"navigate","context":{"path":"%s"}}})json"), *Fixture.PathB);
	const FString DefinitionText = FString::Printf(TEXT(R"json({
		"id": "A2UIFeatureNavigationTest",
		"tabs": [{"id": "A2UIFeatureNavigationTest.Tab", "root": "link"}],
		"toolbar": {"A2UIFeatureNavigationTest.Toolbar": [{"label": "Go", "action": %s}]},
		"components": [{"id": "link", "component": "Text", "text": "B", "action": %s}]
	})json"), *Navigate, *Navigate);
	TSharedPtr<FJsonObject> Definition;
	if (!TestTrue(TEXT("The test feature parses"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(DefinitionText), Definition) && Definition.IsValid()))
	{
		return false;
	}

	const TSharedRef<UE::A2UIFeatures::FFeatureDocument> Document = MakeShared<UE::A2UIFeatures::FFeatureDocument>(SurfaceId, TEXT("A2UIFeatureNavigationTest"));
	Document->Update(Definition.ToSharedRef(), DefinitionText, FString(), false);

	const FString PathA = Fixture.PathA;
	Fixture.Storage->SetScopeData<FA2UIFeatureHostScope>(Fixture.PaneScope, FA2UIFeatureHostScope
	{
		.Provider = MakeShared<FTestProvider>(),
		.GetKey = [PathA](const ICoreProvider&, RowHandle) { return PathA; },
	});

	FTestFeatureContext Context;
	Context.Storage = Fixture.Storage;
	Context.ScopeRow = Fixture.PaneScope;
	Context.TargetRow = Fixture.TargetA;

	UE::A2UIFeatures::FA2UIFeatureFactory Factory(Document);
	Factory.MakeAvailable(Context);
	ON_SCOPE_EXIT
	{
		Factory.RemoveAvailability(Context);
	};

	if (!TestEqual(TEXT("The feature gave the pane its tab"), Context.Tabs.Num(), 1) || !TestTrue(TEXT("The tab makes content"), !!Context.Tabs[0].CreateContent))
	{
		return false;
	}
	const TSharedRef<UE::A2UI::SA2UISurfacePanel> TabPanel = StaticCastSharedRef<UE::A2UI::SA2UISurfacePanel>(Context.Tabs[0].CreateContent());
	TestTrue(TEXT("The tab's link fires"), TabPanel->GetSurface()->TriggerAction(TEXT("link"), FString()));
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The tab's link navigated the pane's context to B"), Fixture.GetCurrentTarget(), Fixture.TargetB);

	Fixture.ShowA();
	const TSharedPtr<UE::A2UI::SA2UISurfacePanel> CommandPanel = Factory.FindCommandPanel(Fixture.PaneScope);
	if (!TestTrue(TEXT("The feature's toolbar entry acts through a command panel"), CommandPanel.IsValid()))
	{
		return false;
	}
	TestFalse(TEXT("The command panel is drawn nowhere"), CommandPanel->GetParentWidget().IsValid());
	TestEqual(TEXT("Back on A"), Fixture.GetCurrentTarget(), Fixture.TargetA);
	TestTrue(TEXT("The command panel's link fires"), CommandPanel->GetSurface()->TriggerAction(TEXT("link"), FString()));
	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestEqual(TEXT("The command panel navigated the pane's context to B"), Fixture.GetCurrentTarget(), Fixture.TargetB);

	// A script an action runs navigates through the navigator the panel makes current, as navigate_to does.
	Fixture.ShowA();
	{
		const UE::A2UI::FA2UINavigationScope Scope(UE::A2UIFeatures::MakeFeatureNavigator(Fixture.PaneScope));
		FString Error;
		TestTrue(TEXT("NavigateTo in the pane's scope navigates"), UE::A2UI::NavigateTo(Fixture.PathB, Error));
	}
	TestEqual(TEXT("NavigateTo in the pane's scope navigated its context to B"), Fixture.GetCurrentTarget(), Fixture.TargetB);
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A path the context's target providers don't resolve fails, with a message, leaving the context as it
// was; a scope under no navigation view navigates with the fallback navigators.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIFeatureNavigationFailedTest, "System.A2UIFeatures.Navigation.FailedAndFallback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIFeatureNavigationFailedTest::RunTest(const FString& Parameters)
{
	using namespace A2UIFeatureNavigationTestsPrivate;

	FNavigationFixture Fixture;
	ON_SCOPE_EXIT
	{
		Fixture.TearDown();
	};
	if (!Fixture.SetUp(*this))
	{
		return false;
	}

	TArray<FString> FallbackPaths;
	UE::A2UI::RegisterFallbackNavigator(TestFallbackName, [&FallbackPaths](const FString& Path, FString& OutError)
	{
		FallbackPaths.Add(Path);
		return true;
	});
	ON_SCOPE_EXIT
	{
		UE::A2UI::UnregisterFallbackNavigator(TestFallbackName);
	};

	const UE::A2UI::FA2UINavigate PaneNavigator = UE::A2UIFeatures::MakeFeatureNavigator(Fixture.PaneScope);
	const RowHandle ViewScopeBefore = Fixture.GetCurrentViewScope();
	FString Error;
	TestFalse(TEXT("A path nothing resolves fails"), PaneNavigator(Fixture.UnknownPath, Error));
	TestTrue(TEXT("The failure names the path"), Error.Contains(Fixture.UnknownPath));
	TestEqual(TEXT("The context is left as it was"), Fixture.GetCurrentViewScope(), ViewScopeBefore);
	TestEqual(TEXT("It still shows A"), Fixture.GetCurrentTarget(), Fixture.TargetA);
	TestFalse(TEXT("The fallback is not asked when the pane's context is found"), FallbackPaths.Contains(Fixture.UnknownPath));

	Error.Reset();
	TestTrue(TEXT("A path the context resolves navigates"), PaneNavigator(Fixture.PathB, Error));
	TestEqual(TEXT("To B"), Fixture.GetCurrentTarget(), Fixture.TargetB);

	const UE::A2UI::FA2UINavigate LoneNavigator = UE::A2UIFeatures::MakeFeatureNavigator(Fixture.LoneScope);
	TestTrue(TEXT("A scope under no view navigates with the fallback"), LoneNavigator(Fixture.PathA, Error));
	TestTrue(TEXT("The fallback got the path"), FallbackPaths.Contains(Fixture.PathA));
	TestEqual(TEXT("The context the scope is not under is left alone"), Fixture.GetCurrentTarget(), Fixture.TargetB);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
