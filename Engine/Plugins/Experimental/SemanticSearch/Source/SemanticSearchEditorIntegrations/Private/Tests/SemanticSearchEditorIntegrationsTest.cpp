// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "ContentBrowser/SemanticSearchCB.h"
#include "ContentBrowserModule.h"
#include "Experimental/ContentBrowserSearchOverride.h"
#include "ISemanticSearchEditorIntegrationsModule.h"
#include "ISemanticSearchModule.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"
#include "UObject/TopLevelAssetPath.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWidget.h"

// The Content Browser search override API is experimental in 5.8.
PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

namespace UE::SemanticSearch::Private::Tests
{

static const TCHAR* EditorIntegrationsModuleName = TEXT("SemanticSearchEditorIntegrations");

/** Builds the asset data of /Engine/BasicShapes/Cube without querying the asset registry. */
static FAssetData MakeEditorIntegrationsCubeAssetData()
{
	return FAssetData(
		FName(TEXT("/Engine/BasicShapes/Cube")),
		FName(TEXT("/Engine/BasicShapes")),
		FName(TEXT("Cube")),
		FTopLevelAssetPath(FName(TEXT("/Script/Engine")), FName(TEXT("StaticMesh"))));
}

/** The asset search override the Content Browser module currently serves to new views, or null. */
static UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* GetEditorIntegrationsActiveSearchOverride()
{
	FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
	return ContentBrowserModule.GetActiveAssetSearchOverride();
}

/**
 * True if Override is the semantic search one: the interface's default item indicator is null, while semantic search
 * gives every item a score badge. Creates a short-lived per-view instance that no view owns.
 */
static bool IsEditorIntegrationsSemanticSearchOverride(const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* Override)
{
	if (!Override)
	{
		return false;
	}
	const TSharedRef<UE::Editor::ContentBrowser::Extension::ICBSearchOverrideInstance> Instance = Override->MakePerViewOverride();
	return Instance->MakeItemExtraStateIcon(MakeEditorIntegrationsCubeAssetData()).IsValid();
}

/**
 * The visibility Widget's bound attribute gives now. A widget caches bound attributes and only refreshes them when
 * Slate lays it out, so a widget that was never shown reports its default visibility until its attributes are updated.
 */
static EVisibility GetEditorIntegrationsBoundVisibility(SWidget& Widget)
{
	Widget.UpdateAllAttributes();
	return Widget.GetVisibility();
}

/** Puts the semantic search override registration back the way it was found at construction. Game thread only. */
class FEditorIntegrationsScopedSearchOverrideRegistration : public FNoncopyable
{
public:
	FEditorIntegrationsScopedSearchOverrideRegistration()
		: bWasRegistered(GetEditorIntegrationsActiveSearchOverride() != nullptr)
	{
	}

	~FEditorIntegrationsScopedSearchOverrideRegistration()
	{
		const bool bIsRegistered = GetEditorIntegrationsActiveSearchOverride() != nullptr;
		if (bWasRegistered && !bIsRegistered)
		{
			UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		}
		else if (!bWasRegistered && bIsRegistered)
		{
			UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
		}
	}

	bool WasRegistered() const
	{
		return bWasRegistered;
	}

private:
	bool bWasRegistered = false;
};

/** A per-view instance that does nothing, for the stand-in override below. */
class FEditorIntegrationsInertSearchOverrideInstance : public UE::Editor::ContentBrowser::Extension::ICBSearchOverrideInstance
{
public:
	virtual TSharedRef<SWidget> GetOverrideModeToggleWidget() override
	{
		return SNullWidget::NullWidget;
	}
	virtual void OnSearchTextChanged(const FText& NewText) override
	{
	}
	virtual void OnSearchTextCommitted(const FText& NewText, ETextCommit::Type CommitType) override
	{
	}
	virtual void OnItemsAvailable(TArrayView<const TSharedPtr<FAssetViewItem>> Items) override
	{
	}
	virtual void SortItemList(TArrayView<TSharedPtr<FAssetViewItem>> Items) override
	{
	}

protected:
	virtual void OnFilteringResetImplementation() override
	{
	}
	virtual void OnAllKnownItemsAvailableImplementation() override
	{
	}
};

/** Stands in for an asset search override that another system registered. */
class FEditorIntegrationsForeignSearchOverride : public UE::Editor::ContentBrowser::Extension::IAssetSearchOverride
{
public:
	virtual TSharedRef<UE::Editor::ContentBrowser::Extension::ICBSearchOverrideInstance> MakePerViewOverride() const override
	{
		return MakeShared<FEditorIntegrationsInertSearchOverrideInstance>();
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsModuleGetTest,
	"System.SemanticSearch.EditorIntegrations.ModuleGet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsModuleGetTest::RunTest(const FString& Parameters)
{
	// Get() loads the module on demand; only check it while the editor already has it, so the test loads nothing.
	if (!TestTrue(TEXT("The editor loads the editor integrations module at startup"),
		FModuleManager::Get().IsModuleLoaded(EditorIntegrationsModuleName)))
	{
		return false;
	}

	UE::SemanticSearch::ISemanticSearchEditorIntegrationsModule& Module = UE::SemanticSearch::ISemanticSearchEditorIntegrationsModule::Get();
	const IModuleInterface* const LoadedModule = FModuleManager::Get().GetModule(EditorIntegrationsModuleName);
	TestTrue(TEXT("Get returns the module the module manager has loaded"), static_cast<const IModuleInterface*>(&Module) == LoadedModule);
	TestTrue(TEXT("Get returns the same module every time"), &UE::SemanticSearch::ISemanticSearchEditorIntegrationsModule::Get() == &Module);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsStartupRegistrationTest,
	"System.SemanticSearch.EditorIntegrations.StartupRegistersSearchOverride",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsStartupRegistrationTest::RunTest(const FString& Parameters)
{
	// The module registers an inert, hidden override at startup even while the feature is disabled, so live enabling works.
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Override = GetEditorIntegrationsActiveSearchOverride();
	if (!TestNotNull(TEXT("The Content Browser has a search override after editor startup, enabled or not"), Override))
	{
		return false;
	}
	TestTrue(TEXT("The registered search override is the semantic search one"), IsEditorIntegrationsSemanticSearchOverride(Override));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsRegistrationRoundTripTest,
	"System.SemanticSearch.EditorIntegrations.RegistrationRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsRegistrationRoundTripTest::RunTest(const FString& Parameters)
{
	// The Content Browser has one override slot, so semantic search can't register while another system holds it.
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Original = GetEditorIntegrationsActiveSearchOverride();
	if (Original && !IsEditorIntegrationsSemanticSearchOverride(Original))
	{
		AddInfo(TEXT("Skipped: another system's search override holds the Content Browser's only override slot."));
		return true;
	}

	// Declared before any change, so the registration found here is back when the test ends, even on failure.
	const FEditorIntegrationsScopedSearchOverrideRegistration RestoreRegistration;

	if (RestoreRegistration.WasRegistered())
	{
		UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
		TestNull(TEXT("Unregistering removes the semantic search override"), GetEditorIntegrationsActiveSearchOverride());

		UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
		TestNull(TEXT("Unregistering again while unregistered is a no-op"), GetEditorIntegrationsActiveSearchOverride());

		UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Reregistered = GetEditorIntegrationsActiveSearchOverride();
		TestNotNull(TEXT("Registering after unregistering serves an override to new views again"), Reregistered);
		TestTrue(TEXT("The registered override is the semantic search one"), IsEditorIntegrationsSemanticSearchOverride(Reregistered));

		// A failed registration fires an ensure, which fails this test.
		UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		TestTrue(TEXT("Registering again while registered keeps the same override"), GetEditorIntegrationsActiveSearchOverride() == Reregistered);
	}
	else
	{
		UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Registered = GetEditorIntegrationsActiveSearchOverride();
		TestNotNull(TEXT("Registering serves an override to new views"), Registered);
		TestTrue(TEXT("The registered override is the semantic search one"), IsEditorIntegrationsSemanticSearchOverride(Registered));

		// A failed registration fires an ensure, which fails this test.
		UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		TestTrue(TEXT("Registering again while registered keeps the same override"), GetEditorIntegrationsActiveSearchOverride() == Registered);

		UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
		TestNull(TEXT("Unregistering removes the semantic search override"), GetEditorIntegrationsActiveSearchOverride());

		UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
		TestNull(TEXT("Unregistering again while unregistered is a no-op"), GetEditorIntegrationsActiveSearchOverride());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsForeignOverrideTest,
	"System.SemanticSearch.EditorIntegrations.UnregisterKeepsForeignOverride",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsForeignOverrideTest::RunTest(const FString& Parameters)
{
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Original = GetEditorIntegrationsActiveSearchOverride();
	if (Original && !IsEditorIntegrationsSemanticSearchOverride(Original))
	{
		AddInfo(TEXT("Skipped: another system's search override holds the Content Browser's only override slot."));
		return true;
	}

	FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
	const FEditorIntegrationsScopedSearchOverrideRegistration RestoreRegistration;

	TUniquePtr<FEditorIntegrationsForeignSearchOverride> ForeignOverride = MakeUnique<FEditorIntegrationsForeignSearchOverride>();
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Foreign = ForeignOverride.Get();

	// Runs before RestoreRegistration, which only checks whether any override is present and would leave the stand-in in place.
	ON_SCOPE_EXIT
	{
		if (GetEditorIntegrationsActiveSearchOverride() == Foreign)
		{
			ContentBrowserModule.UnregisterAssetSearchOverride();
		}
	};

	if (RestoreRegistration.WasRegistered())
	{
		UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
	}
	if (!TestTrue(TEXT("The stand-in override registers into the empty slot"), ContentBrowserModule.RegisterAssetSearchOverride(MoveTemp(ForeignOverride))))
	{
		return false;
	}

	UE::SemanticSearch::ContentBrowser::UnregisterContentBrowserExtension();
	TestTrue(TEXT("Unregistering semantic search leaves another system's override in place"), GetEditorIntegrationsActiveSearchOverride() == Foreign);

	ContentBrowserModule.UnregisterAssetSearchOverride();
	if (RestoreRegistration.WasRegistered())
	{
		UE::SemanticSearch::ContentBrowser::RegisterContentBrowserExtension();
		TestTrue(TEXT("Semantic search registers again once the other system's override is gone"),
			IsEditorIntegrationsSemanticSearchOverride(GetEditorIntegrationsActiveSearchOverride()));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsPerViewIdleTest,
	"System.SemanticSearch.EditorIntegrations.PerViewOverrideStartsIdle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsPerViewIdleTest::RunTest(const FString& Parameters)
{
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Override = GetEditorIntegrationsActiveSearchOverride();
	if (!IsEditorIntegrationsSemanticSearchOverride(Override))
	{
		AddInfo(TEXT("Skipped: the semantic search override isn't registered (see StartupRegistersSearchOverride)."));
		return true;
	}

	const bool bFeatureEnabled = UE::SemanticSearch::ISemanticSearchModule::IsEnabled();
	const TSharedRef<UE::Editor::ContentBrowser::Extension::ICBSearchOverrideInstance> Instance = Override->MakePerViewOverride();

	if (!bFeatureEnabled)
	{
		TestFalse(TEXT("A view created while the feature is disabled starts with semantic search off"), Instance->IsOverrideActive());
	}
	TestFalse(TEXT("A new view has no search results pending"), Instance->HasPendingResults());
	TestFalse(TEXT("A new view with no search text has no search pending"), Instance->IsSearchPending());
	TestFalse(TEXT("A new view with no search text keeps the Content Browser's own sort"), Instance->IsSortOverridden());

	const TSharedRef<SWidget> ToggleWidget = Instance->GetOverrideModeToggleWidget();
	TestTrue(TEXT("The semantic search toggle is shown only while the feature is enabled"),
		GetEditorIntegrationsBoundVisibility(*ToggleWidget) == (bFeatureEnabled ? EVisibility::Visible : EVisibility::Collapsed));

	const FAssetData Cube = MakeEditorIntegrationsCubeAssetData();
	const TSharedPtr<SWidget> Badge = Instance->MakeItemExtraStateIcon(Cube);
	if (TestTrue(TEXT("Every item gets a score badge, whether or not the override is active"), Badge.IsValid()))
	{
		TestTrue(TEXT("The score badge is collapsed while the view has no score for the asset"),
			GetEditorIntegrationsBoundVisibility(*Badge) == EVisibility::Collapsed);
	}

	const TSharedPtr<SWidget> ToolTip = Instance->MakeItemExtraStateToolTip(Cube);
	if (TestTrue(TEXT("Every item gets score tooltip rows, whether or not the override is active"), ToolTip.IsValid()))
	{
		TestTrue(TEXT("The score tooltip rows are collapsed while the view has no score for the asset"),
			GetEditorIntegrationsBoundVisibility(*ToolTip) == EVisibility::Collapsed);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEditorIntegrationsPerViewQueryTest,
	"System.SemanticSearch.EditorIntegrations.PerViewOverrideTracksSearchText",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEditorIntegrationsPerViewQueryTest::RunTest(const FString& Parameters)
{
	const UE::Editor::ContentBrowser::Extension::IAssetSearchOverride* const Override = GetEditorIntegrationsActiveSearchOverride();
	if (!IsEditorIntegrationsSemanticSearchOverride(Override))
	{
		AddInfo(TEXT("Skipped: the semantic search override isn't registered (see StartupRegistersSearchOverride)."));
		return true;
	}

	// The instance belongs to no view, so its refresh requests go nowhere and no filter pass or search starts.
	const TSharedRef<UE::Editor::ContentBrowser::Extension::ICBSearchOverrideInstance> Instance = Override->MakePerViewOverride();

	// The Content Browser only forwards search text while the override is active.
	if (!Instance->IsOverrideActive())
	{
		Instance->ToggleOverride();
	}
	if (!TestTrue(TEXT("Toggling turns the override on"), Instance->IsOverrideActive()))
	{
		return false;
	}

	Instance->OnSearchTextChanged(FText::FromString(TEXT("red cube")));
	TestTrue(TEXT("Results for new search text count as pending until its search has run"), Instance->IsSearchPending());
	TestTrue(TEXT("The override sorts the results while there is search text"), Instance->IsSortOverridden());
	TestFalse(TEXT("No semantic request is in flight before the view's filter pass starts the search"), Instance->HasPendingResults());

	Instance->OnSearchTextChanged(FText::GetEmpty());
	TestFalse(TEXT("Clearing the search text gives sorting back to the Content Browser"), Instance->IsSortOverridden());
	TestFalse(TEXT("Clearing the search text starts no semantic request"), Instance->HasPendingResults());
	return true;
}

} // namespace UE::SemanticSearch::Private::Tests

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#endif // WITH_DEV_AUTOMATION_TESTS
