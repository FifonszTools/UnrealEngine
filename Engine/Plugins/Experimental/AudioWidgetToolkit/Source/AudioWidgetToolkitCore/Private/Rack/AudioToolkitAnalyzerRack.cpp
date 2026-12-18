// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rack/AudioToolkitAnalyzerRack.h"

#include "Algo/AnyOf.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "Rack/AudioToolkitAnalyzerRackUnitRegistry.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AudioToolkitAnalyzerRack"

namespace UE::Audio::WidgetToolkit
{
	namespace AnalyzerRackUtils
	{
		FName MakeLayoutName(FName InBaseName, TConstArrayView<FName> InUnitTypeNames)
		{
			TArray<FName> SortedNames(InUnitTypeNames);
			SortedNames.Sort(FNameLexicalLess());

			TStringBuilder<256> Builder;
			Builder << InBaseName;

			for (const FName UnitTypeName : SortedNames)
			{
				Builder << '_' << UnitTypeName;
			}

			return FName(Builder.ToView());
		}

		TSharedRef<FTabManager::FLayout> LoadLayout(const FString& InSavedLayout, const TSharedRef<FTabManager::FLayout>& InDefaultLayout)
		{
			if (InSavedLayout.IsEmpty())
			{
				return InDefaultLayout;
			}

			const TSharedPtr<FTabManager::FLayout> SavedLayout = FTabManager::FLayout::NewFromString(InSavedLayout);
			// FTabManager::RestoreFrom builds no widget from a layout without a primary area, such as a hand-edited save.
			const bool bUsable = SavedLayout.IsValid() && SavedLayout->GetPrimaryArea().IsValid() && SavedLayout->GetLayoutName() == InDefaultLayout->GetLayoutName();

			return bUsable ? SavedLayout.ToSharedRef() : InDefaultLayout;
		}

		TArray<FText> GetDistinctSourceDisplayNames(TConstArrayView<TSharedRef<IAudioDataProviderHandle>> InProviders)
		{
			TArray<FText> Names;

			for (const TSharedRef<IAudioDataProviderHandle>& Provider : InProviders)
			{
				const FText Name = Provider->GetSourceDisplayName();
				const bool bRepeat = Algo::AnyOf(Names, [&Name](const FText& InName) { return InName.EqualTo(Name); });

				if (!Name.IsEmpty() && !bRepeat)
				{
					Names.Add(Name);
				}
			}

			return Names;
		}
	}

	FAudioToolkitAnalyzerRack::FAudioToolkitAnalyzerRack(const FAudioToolkitAnalyzerRackParams& InParams)
		: Settings(InParams.Settings)
		, OnSettingsChanged(InParams.OnSettingsChanged)
		, OnResetAnalysis(InParams.OnResetAnalysis)
	{
		using namespace AnalyzerRackUtils;

		TArray<FName> FedUnitTypeNames;
		TArray<TSharedRef<IAudioDataProviderHandle>> FedProviders;

		for (const FAudioToolkitAnalyzerRackUnitType& UnitType : FAudioToolkitAnalyzerRackUnitRegistry::Get().GetUnitTypes())
		{
			const TSharedPtr<IAudioDataProviderHandle> Provider = UnitType.FindAcceptedProvider(InParams.Providers);

			if (Provider.IsValid() && ensureMsgf(UnitType.MakeUnit.IsSet(), TEXT("Analyzer rack unit type '%s' has no MakeUnit."), *UnitType.Name.ToString()))
			{
				FedUnitTypes.Add(FFedUnitType{
					.Type     = UnitType,
					.Provider = Provider.ToSharedRef() });

				FedUnitTypeNames.Add(UnitType.Name);
				FedProviders.Add(Provider.ToSharedRef());
			}
		}

		const FName BaseLayoutName = InParams.LayoutName.IsNone() ? FName("AudioWidgetToolkit_AnalyzerRack") : InParams.LayoutName;
		LayoutName = MakeLayoutName(BaseLayoutName, FedUnitTypeNames);
		SourceDisplayNames = GetDistinctSourceDisplayNames(FedProviders);
	}

	FAudioToolkitAnalyzerRack::~FAudioToolkitAnalyzerRack()
	{
		CloseTabManager();
	}

	TSharedRef<SWidget> FAudioToolkitAnalyzerRack::CreateWidget(const TSharedRef<SDockTab>& InDockTab, const FSpawnTabArgs& InSpawnTabArgs)
	{
		using namespace AnalyzerRackUtils;

		CloseTabManager();

		TabManager = FGlobalTabmanager::Get()->NewTabManager(InDockTab);
		TabManager->SetOnPersistLayout(FTabManager::FOnPersistLayout::CreateSP(this, &FAudioToolkitAnalyzerRack::HandlePersistLayout));

		for (int32 FedUnitTypeIndex = 0; FedUnitTypeIndex < FedUnitTypes.Num(); ++FedUnitTypeIndex)
		{
			const FAudioToolkitAnalyzerRackUnitType& UnitType = FedUnitTypes[FedUnitTypeIndex].Type;

			TabManager->RegisterTabSpawner(UnitType.Name, FOnSpawnTab::CreateSP(this, &FAudioToolkitAnalyzerRack::SpawnUnitTab, FedUnitTypeIndex))
				.SetDisplayName(UnitType.DisplayName)
				.SetIcon(UnitType.Icon)
				.SetCanSidebarTab(false);
		}

		constexpr bool bForceSmallIcons = true;

		FSlimHorizontalToolBarBuilder ToolBarBuilder(nullptr, FMultiBoxCustomization::None, nullptr, bForceSmallIcons);
		ToolBarBuilder.AddComboButton(
			FUIAction(),
			FOnGetContent::CreateSP(this, &FAudioToolkitAnalyzerRack::MakeUnitsMenu),
			LOCTEXT("AnalyzersLabel", "Analyzers"),
			LOCTEXT("AnalyzersToolTip", "Show or hide analyzers"),
			FSlateIcon(),
			bForceSmallIcons);

		const TSharedRef<FTabManager::FLayout> Layout = LoadLayout(Settings.Layout, MakeDefaultLayout());

		// Closing the host's tab closes the units' tabs too, also those undocked into their own windows.
		InDockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateSP(this, &FAudioToolkitAnalyzerRack::HandleHostTabClosed));
		HostTab = InDockTab;

		const TSharedRef<SWidget> UnitTabs = TabManager->RestoreFrom(Layout, InSpawnTabArgs.GetOwnerWindow()).ToSharedRef();

		const FText SourceCaption = FText::Join(LOCTEXT("SourceDisplayNameSeparator", ", "), SourceDisplayNames);

		return SNew(SVerticalBox)

			// Toolbar
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)

				// Source display names
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(SourceCaption)
					.ToolTipText(SourceCaption)
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]

				// Analyzers menu
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					ToolBarBuilder.MakeWidget()
				]
			]

			// Unit tabs
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(UnitTabsBox, SBox)
				[
					UnitTabs
				]
			];
	}

	void FAudioToolkitAnalyzerRack::Close()
	{
		CloseTabManager();
	}

	const FAudioToolkitAnalyzerRackSettings& FAudioToolkitAnalyzerRack::GetSettings() const
	{
		return Settings;
	}

	TSharedRef<FTabManager::FLayout> FAudioToolkitAnalyzerRack::MakeDefaultLayout() const
	{
		const TSharedRef<FTabManager::FArea> PrimaryArea = FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Vertical);

		for (const FFedUnitType& FedUnitType : FedUnitTypes)
		{
			const FAudioToolkitAnalyzerRackUnitType& UnitType = FedUnitType.Type;

			PrimaryArea->Split(
				FTabManager::NewStack()
				->SetSizeCoefficient(UnitType.SizeCoefficient)
				->SetHideTabWell(true)
				->AddTab(UnitType.Name, UnitType.bOpenByDefault ? ETabState::OpenedTab : ETabState::ClosedTab));
		}

		return FTabManager::NewLayout(LayoutName)->AddArea(PrimaryArea);
	}

	TSharedRef<SDockTab> FAudioToolkitAnalyzerRack::SpawnUnitTab(const FSpawnTabArgs& InArgs, int32 InFedUnitTypeIndex)
	{
		const FFedUnitType& FedUnitType = FedUnitTypes[InFedUnitTypeIndex];
		const FName UnitTypeName = FedUnitType.Type.Name;
		const FString* const SavedSettings = Settings.UnitSettings.Find(UnitTypeName);

		const TSharedRef<IAudioToolkitAnalyzerRackUnit> Unit = FedUnitType.Type.MakeUnit(FAudioToolkitAnalyzerRackUnitParams{
			.Provider            = FedUnitType.Provider,
			.SettingsText        = SavedSettings ? *SavedSettings : FString(),
			.OnSettingsChanged   = FSimpleDelegate::CreateSP(this, &FAudioToolkitAnalyzerRack::HandleUnitSettingsChanged, UnitTypeName),
			.OnResetHostAnalysis = OnResetAnalysis });

		OpenUnits.Add(UnitTypeName, Unit);

		return SNew(SDockTab)
			.Clipping(EWidgetClipping::ClipToBounds)
			.Label(FedUnitType.Type.DisplayName)
			.OnTabClosed(this, &FAudioToolkitAnalyzerRack::HandleUnitTabClosed, UnitTypeName)
			[
				Unit->GetWidget()
			];
	}

	TSharedRef<SWidget> FAudioToolkitAnalyzerRack::MakeUnitsMenu()
	{
		constexpr bool bCloseWindowAfterMenuSelection = true;

		FMenuBuilder MenuBuilder(bCloseWindowAfterMenuSelection, nullptr);

		// With several sources, each entry names its unit's source, which the toolbar caption cannot tell.
		const bool bNameSources = SourceDisplayNames.Num() > 1;

		for (const FFedUnitType& FedUnitType : FedUnitTypes)
		{
			const FAudioToolkitAnalyzerRackUnitType& UnitType = FedUnitType.Type;
			const FText SourceDisplayName = FedUnitType.Provider->GetSourceDisplayName();
			const FText EntryLabel = (bNameSources && !SourceDisplayName.IsEmpty())
				? FText::Format(LOCTEXT("UnitWithSourceLabel", "{0} - {1}"), UnitType.DisplayName, SourceDisplayName)
				: UnitType.DisplayName;

			MenuBuilder.AddMenuEntry(
				EntryLabel,
				FText::GetEmpty(),
				UnitType.Icon,
				FUIAction(
					FExecuteAction::CreateSP(this, &FAudioToolkitAnalyzerRack::ToggleUnitTab, UnitType.Name),
					FCanExecuteAction(),
					FIsActionChecked::CreateSP(this, &FAudioToolkitAnalyzerRack::IsUnitTabOpen, UnitType.Name)),
				NAME_None,
				EUserInterfaceActionType::ToggleButton);
		}

		return MenuBuilder.MakeWidget();
	}

	void FAudioToolkitAnalyzerRack::ToggleUnitTab(FName InUnitTypeName)
	{
		if (!TabManager.IsValid())
		{
			return;
		}

		const TSharedPtr<SDockTab> LiveTab = TabManager->FindExistingLiveTab(FTabId(InUnitTypeName));

		if (LiveTab.IsValid())
		{
			LiveTab->RequestCloseTab();
		}
		else
		{
			TabManager->TryInvokeTab(FTabId(InUnitTypeName));
		}

		TabManager->SavePersistentLayout();
	}

	bool FAudioToolkitAnalyzerRack::IsUnitTabOpen(FName InUnitTypeName) const
	{
		return OpenUnits.Contains(InUnitTypeName);
	}

	void FAudioToolkitAnalyzerRack::HandleUnitTabClosed(TSharedRef<SDockTab> InTab, FName InUnitTypeName)
	{
		const TSharedRef<IAudioToolkitAnalyzerRackUnit>* const Unit = OpenUnits.Find(InUnitTypeName);

		if (Unit == nullptr)
		{
			return;
		}

		// The unit reports an edit only once it is done, so an edit still in progress (an open color picker) is saved here.
		const bool bSettingsChanged = StoreUnitSettings(InUnitTypeName, **Unit);
		OpenUnits.Remove(InUnitTypeName);

		if (bSettingsChanged)
		{
			OnSettingsChanged.ExecuteIfBound(Settings);
		}
	}

	void FAudioToolkitAnalyzerRack::HandleUnitSettingsChanged(FName InUnitTypeName)
	{
		const TSharedRef<IAudioToolkitAnalyzerRackUnit>* const Unit = OpenUnits.Find(InUnitTypeName);

		if (Unit == nullptr)
		{
			return;
		}

		StoreUnitSettings(InUnitTypeName, **Unit);

		OnSettingsChanged.ExecuteIfBound(Settings);
	}

	bool FAudioToolkitAnalyzerRack::StoreUnitSettings(FName InUnitTypeName, const IAudioToolkitAnalyzerRackUnit& InUnit)
	{
		const FString SettingsText = InUnit.GetSettingsText();
		const FString* const StoredSettingsText = Settings.UnitSettings.Find(InUnitTypeName);

		if (StoredSettingsText ? *StoredSettingsText == SettingsText : SettingsText.IsEmpty())
		{
			return false;
		}

		Settings.UnitSettings.Add(InUnitTypeName, SettingsText);

		return true;
	}

	void FAudioToolkitAnalyzerRack::HandlePersistLayout(const TSharedRef<FTabManager::FLayout>& InLayout)
	{
		Settings.Layout = InLayout->ToString();

		OnSettingsChanged.ExecuteIfBound(Settings);
	}

	void FAudioToolkitAnalyzerRack::HandleHostTabClosed(TSharedRef<SDockTab> InTab)
	{
		// The closing tab is running this callback, so it keeps its binding rather than having it cleared mid-call.
		HostTab.Reset();

		CloseTabManager();
	}

	void FAudioToolkitAnalyzerRack::CloseTabManager()
	{
		if (!TabManager.IsValid())
		{
			return;
		}

		// Units are released below without their tabs reporting a close, so their edits still in progress are saved here.
		bool bUnitSettingsChanged = false;

		for (const TPair<FName, TSharedRef<IAudioToolkitAnalyzerRackUnit>>& OpenUnit : OpenUnits)
		{
			bUnitSettingsChanged |= StoreUnitSettings(OpenUnit.Key, *OpenUnit.Value);
		}

		// Slate saves most layout changes 5 s late, so save now, while the unit tabs are up: without them the layout has no area.
		// Closing every tab must not save a layout with all of them closed.
		// Called directly, not through the persist handler: in the destructor that CreateSP handler can no longer run.
		if (UnitTabsBox.IsValid())
		{
			HandlePersistLayout(TabManager->PersistLayout());
		}
		else if (bUnitSettingsChanged)
		{
			OnSettingsChanged.ExecuteIfBound(Settings);
		}

		// A replaced or released rack's host tab must not close the tabs of a later rack.
		if (const TSharedPtr<SDockTab> PinnedHostTab = HostTab.Pin())
		{
			PinnedHostTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback());
		}

		HostTab.Reset();

		TabManager->SetOnPersistLayout(FTabManager::FOnPersistLayout());
		TabManager->UnregisterAllTabSpawners();
		TabManager->CloseAllAreas();

		// The area reaches the tab manager through a weak pointer that Slate converts to a reference whenever it paints.
		if (const TSharedPtr<SBox> PinnedUnitTabsBox = UnitTabsBox.Pin())
		{
			PinnedUnitTabsBox->SetContent(SNullWidget::NullWidget);
		}

		TabManager.Reset();
		UnitTabsBox.Reset();

		// Every unit detaches from its provider, also when a closed tab did not report its closing.
		OpenUnits.Reset();
	}
}

#undef LOCTEXT_NAMESPACE
