// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "FeatureOrchestratorPane.h"

#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Elements/Columns/TypedElementSlateWidgetColumns.h"
#include "Widgets/SWindow.h"
#include "FeatureOrchestratorTabLayout.h"
#include "FeatureSpaceLayout.h"
#include "FeatureSpacePicker.h"
#include "FeatureSpacePins.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Algo/StableSort.h"
#include "Misc/Guid.h"
#include "CoreGlobals.h"
#include "Styling/AppStyle.h"
#include "ToolMenu.h"
#include "ToolMenuContext.h"
#include "ToolMenus.h"
#include "Framework/MultiBox/MultiBox.h"
#include "TedsFeatureOrchestratorColumns.h"
#include "TedsFeatureOrchestratorFactory.h"
#include "TedsFeatureOrchestratorModule.h"
#include "TedsFeatureOrchestratorSpaceStore.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "FeatureOrchestratorPane"

DEFINE_LOG_CATEGORY_STATIC(LogFeatureOrchestratorSpaces, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogFeatureOrchestratorMenus, Log, All);

namespace UE::Editor::DataStorage::FeatureOrchestrator::Private
{
	FString JoinTabIds(const TSet<FName>& TabIds)
	{
		TArray<FString> Names;
		for (const FName TabId : TabIds)
		{
			Names.Add(TabId.ToString());
		}
		Names.Sort();
		return FString::Join(Names, TEXT(", "));
	}

	/** The tabs a layout has in each state, for the log. */
	FString DescribeTabStates(const FTabManager::FLayout& Layout)
	{
		TArray<FString> Entries;
		for (const TPair<FName, ETabState::Type>& Tab : SpaceLayout::GetTabStates(Layout))
		{
			Entries.Add(FString::Printf(TEXT("%s=%d"), *Tab.Key.ToString(), static_cast<int32>(Tab.Value)));
		}
		Entries.Sort();
		return FString::Join(Entries, TEXT(", "));
	}
}

FFeatureOrchestratorPanelConstructor::FFeatureOrchestratorPanelConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FFeatureOrchestratorPanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::FeatureOrchestrator;

	const UTedsFeatureOrchestratorFactory* Factory = DataStorage->FindFactory<UTedsFeatureOrchestratorFactory>();
	if (!Factory || Factory->GetAllFeaturesQuery() == InvalidQueryHandle)
	{
		return nullptr;
	}

	return SNew(SFeatureOrchestratorPane)
		.DataStorage(DataStorage)
		.AllFeaturesQuery(Factory->GetAllFeaturesQuery())
		.TargetRow(TargetRow)
		.WidgetRow(WidgetRow);
}


namespace UE::Editor::DataStorage::FeatureOrchestrator
{

/**
 * The tab manager a document tab's panes show their menu bar on. FGlobalTabmanager takes a major tab's menu bar from the
 * first tab manager registered for it. The panes' own aren't registered (see FFeatureOrchestratorTabManager), so this one is.
 */
struct FMenuHoist
{
	TWeakPtr<SDockTab> OwnerTab;

	/**
	 * The tab manager the menu bar is set on, which the hoist registered for the tab. Null when the tab's host registered one
	 * of its own: that one's menu bar is the host's, so the panes in that tab have none.
	 */
	TSharedPtr<FTabManager> Manager;

	/** The pane whose menu bar is shown, and the last frame it was drawn in. The raw pointer is compared while it is destroyed. */
	const SFeatureOrchestratorPane* Claimant = nullptr;
	TWeakPtr<SFeatureOrchestratorPane> ClaimantWeak;
	uint64 ClaimantFrame = 0;

	/**
	 * The menu bar shown, and every pane of the tab, whose own tab managers are given it too. A tab well that brings a tab to
	 * the front, as clicking in a pane's tab does, asks that tab's manager for the window's menu bar, and a manager without
	 * one would clear it, so a pane's manager answers with the bar the document tab shows.
	 */
	TSharedPtr<FMultiBox> MenuMultiBox;
	TSharedPtr<SWidget> MenuWidget;
	TArray<TWeakPtr<SFeatureOrchestratorPane>> Panes;
};

namespace Private
{
	TArray<TSharedRef<FMenuHoist>>& GetMenuHoists()
	{
		static TArray<TSharedRef<FMenuHoist>> Hoists;
		return Hoists;
	}

	/**
	 * Drops the hoists of document tabs that are gone, with the tab managers they registered. A hoist is kept for as long as
	 * its tab lives, even with no pane: FGlobalTabmanager keeps a sub manager's entry until its tab goes, so a second one for
	 * the same tab would never be found.
	 */
	void PruneMenuHoists()
	{
		GetMenuHoists().RemoveAll([](const TSharedRef<FMenuHoist>& Hoist)
		{
			return !Hoist->OwnerTab.IsValid();
		});
	}

	TSharedRef<FMenuHoist> FindOrAddMenuHoist(const TSharedRef<SDockTab>& OwnerTab)
	{
		PruneMenuHoists();

		TArray<TSharedRef<FMenuHoist>>& Hoists = GetMenuHoists();
		for (const TSharedRef<FMenuHoist>& Hoist : Hoists)
		{
			if (Hoist->OwnerTab.Pin() == OwnerTab)
			{
				return Hoist;
			}
		}

		const TSharedRef<FMenuHoist> Hoist = MakeShared<FMenuHoist>();
		Hoist->OwnerTab = OwnerTab;
		if (FGlobalTabmanager::Get()->GetTabManagerForMajorTab(OwnerTab).IsValid())
		{
			// Setting the panes' bar on the host's manager would replace the host's own menu bar, and clear it when they go.
			UE_LOGF(LogFeatureOrchestratorMenus, Log, "Document tab '%ls' already has a tab manager, which shows its host's menu bar. Its orchestrator panes have no menu bar.",
				*OwnerTab->GetTabLabel().ToString());
		}
		else
		{
			Hoist->Manager = FGlobalTabmanager::Get()->NewTabManager(OwnerTab);
		}
		Hoists.Add(Hoist);
		return Hoist;
	}
}

void SFeatureOrchestratorPane::Construct(const FArguments& InArgs)
{
	DataStorage = InArgs._DataStorage;
	TargetRow = InArgs._TargetRow;
	WidgetRow = InArgs._WidgetRow;
	ContextStore.Reset(NewObject<UTedsFeatureContextStore>());

	TSharedPtr<SDockTab> HostTab;
	TSharedPtr<IFeatureSpaceStore> HostSpaceStore;
	TArray<FSlateIcon> HostSpaceIcons;
	FName SpacePinsKey;
	bool bShowSpacePicker = true;
	if (DataStorage)
	{
		// A scope of its own, under the one it is built in, which is where its host published what it hosts it with.
		ScopeRow = DataStorage->AddScopeRow(TEXT("Feature Orchestrator"), Scope::GetCurrentScope());
		if (const FFeatureOrchestratorHostScope* HostScope = DataStorage->GetScopeData<FFeatureOrchestratorHostScope>(ScopeRow))
		{
			HostTab = HostScope->OwnerTab.Pin();
			bShowSpacePicker = HostScope->bShowSpacePicker;
			HostShownSpaceModel = HostScope->ShownSpaceModel;
			HostShownMenuModel = HostScope->ShownMenuModel;
			HostShownTarget = HostScope->ShownTarget;
			HostSpaceStore = HostScope->SpaceStore.IsValid() ? HostScope->SpaceStore : GetFileSpaceStore(HostScope->SpacesKey);
			HostSpaceIcons = HostScope->SpaceIcons;
			MenuBarName = HostScope->MenuBarName;
			SpacePinsKey = HostScope->SpacePinsKey;
			HostAddMenuContext = HostScope->AddMenuContext;
		}
	}
	if (MenuBarName.IsNone())
	{
		MenuBarName = DefaultMenuBarName;
	}
	MenuModel->ContextRow = WidgetRow;
	MenuModel->TargetRow = TargetRow;

	// The tab manager the document tab takes its menu bar from. The panes' own aren't registered with FGlobalTabmanager at all.
	if (HostTab.IsValid())
	{
		OwnerTab = HostTab;
		MenuHoist = Private::FindOrAddMenuHoist(HostTab.ToSharedRef());
	}

	TabLayout = MakeShared<FFeatureOrchestratorTabLayout>(HostTab);

	// The pane's own tab manager shows the document tab's menu bar too, so focusing one of its tabs keeps it.
	if (MenuHoist.IsValid())
	{
		MenuHoist->Panes.Add(SharedThis(this));
		TabLayout->GetTabManager()->SetAllowWindowMenuBar(true);
		if (MenuHoist->MenuWidget.IsValid())
		{
			TabLayout->GetTabManager()->SetMenuMultiBox(MenuHoist->MenuMultiBox, MenuHoist->MenuWidget);
		}
	}

	// The windows of a pane's floated tabs are out while it is the pane its document tab shows, which it becomes by claiming the
	// menu bar. Without a document tab, it is the only pane there is.
	TabLayout->GetTabManager()->SetActive(!MenuHoist.IsValid());

	// The pins are the host's, shared by its panes and kept in the user's settings.
	SpaceModel = MakeShared<FFeatureSpaceModel>(RegisteredTabIds, SpacePins::Get(SpacePinsKey.IsNone() ? MenuBarName : SpacePinsKey), SpacePins::GetSegmentSlots());
	SpaceModel->SetStore(HostSpaceStore);
	SpaceModel->SetIconChoices(MoveTemp(HostSpaceIcons));

	// Restores the layout the space model computes. It reads nothing but that signal, so it is dirty exactly when the layout,
	// or anything the layout is computed from, changed.
	ApplySpaceLayoutEffect = Signals::EffectLambda([WeakThis = TWeakPtr<SFeatureOrchestratorPane>(SharedThis(this))]
	{
		const TSharedPtr<SFeatureOrchestratorPane> Pane = WeakThis.Pin();
		if (!Pane.IsValid() || Pane->bTearingDown)
		{
			return;
		}

		const TSharedPtr<FTabManager::FLayout> Layout = Pane->SpaceModel->GetLayoutToApply()->Get();

		// Restoring spawns the tabs, and what their content reads must not become a dependency of the effect.
		Signals::FUntrackScope Untracked;
		Pane->ApplySpaceLayout(Layout);
	});

	// Without a document tab there is no pane shown in it to take turns with, so this one's spaces are the ones the host shows.
	if (!MenuHoist.IsValid())
	{
		ShowSpacesInHost();
	}

	if (!DataStorage || !DataStorage->IsRowAvailable(TargetRow) || !DataStorage->IsRowAvailable(WidgetRow))
	{
		ChildSlot[ SNullWidget::NullWidget ];
		return;
	}

	const TSharedRef<SVerticalBox> Content = SNew(SVerticalBox);
	if (bShowSpacePicker)
	{
		Content->AddSlot()
		.AutoHeight()
		.HAlign(HAlign_Right)
		.Padding(0.0f, 0.0f, 4.0f, 2.0f)
		[
			SNew(SFeatureSpacePicker)
			.Model(Signals::Writable(SpaceModel))
		];
	}
	Content->AddSlot()
	.FillHeight(1.0f)
	[
		TabLayout->GetWidget()
	];
	ChildSlot[ Content ];

	TabLayout->OnLayoutChanged().AddSP(this, &SFeatureOrchestratorPane::HandleLayoutChanged);
	TabLayout->OnRegisteredTabsChanged().AddSP(this, &SFeatureOrchestratorPane::HandleRegisteredTabsChanged);

	// So the features' context can be reached from the widget row, such as to take a feature away when its factory goes.
	DataStorage->AddColumn(WidgetRow, FFeatureContextColumn
	{
		.FeatureContext = TSharedPtr<IFeatureContext>(TSharedPtr<SFeatureOrchestratorPane>(SharedThis(this)), static_cast<IFeatureContext*>(this)),
	});

	// The TEDS widget container removes a row with this tag as it is destroyed, before it lets go of the pane, and the
	// relation rows holding the features' instances go with it. The pane removes the row itself instead, once it has
	// shut its features down.
	if (DataStorage->HasColumns<FTypedElementSlateWidgetReferenceDeletesRowTag>(WidgetRow))
	{
		DataStorage->RemoveColumns<FTypedElementSlateWidgetReferenceDeletesRowTag>(WidgetRow);
		bOwnsWidgetRow = true;
	}

	CreateFeatureInstances(InArgs._AllFeaturesQuery);
	IntegrateFeatureFactories();

	// The first pass of the features has registered their tabs and spaces, so the pane starts in a space with all of them in place.
	Flush();
}

SFeatureOrchestratorPane::~SFeatureOrchestratorPane()
{
	bTearingDown = true;

	// Looked up again rather than trusting the cached pointer: the pane can outlive TEDS on editor shutdown.
	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (Storage && Storage == DataStorage)
	{
		RemoveAllAvailability();
	}

	// The host shows no spaces until another pane's are shown.
	if (HostShownSpaceModel.IsValid() && HostShownSpaceModel->Get() == SpaceModel)
	{
		HostShownSpaceModel->Set(TSharedPtr<FFeatureSpaceModel>());
	}
	if (HostShownMenuModel.IsValid() && HostShownMenuModel->Get() == MenuModel)
	{
		HostShownMenuModel->Set(TSharedPtr<FFeatureMenuModel>());
	}

	if (MenuHoist.IsValid() && MenuHoist->Claimant == this)
	{
		MenuHoist->Claimant = nullptr;
		MenuHoist->ClaimantWeak.Reset();
		if (MenuHoist->Manager.IsValid() && FSlateApplication::IsInitialized())
		{
			SetHoistMenuBar(*MenuHoist, nullptr, nullptr);
		}
	}
	if (MenuHoist.IsValid())
	{
		MenuHoist->Panes.RemoveAll([this](const TWeakPtr<SFeatureOrchestratorPane>& Pane) { return !Pane.IsValid() || Pane.Pin().Get() == this; });
	}

	// A pane usually goes with its document tab, so this is when that tab's hoist can go too, rather than at the next pane
	// built or at shutdown.
	if (MenuHoist.IsValid())
	{
		MenuHoist.Reset();
		Private::PruneMenuHoists();
	}

	if (Storage && Storage == DataStorage && Storage->IsRowAvailable(ScopeRow))
	{
		Storage->RemoveScopeRow(ScopeRow);
	}

	if (Storage && Storage == DataStorage && Storage->IsRowAvailable(WidgetRow))
	{
		// Last, as the features were shut down through the relation rows that go with it.
		if (bOwnsWidgetRow)
		{
			Storage->RemoveRow(WidgetRow);
		}
		else
		{
			Storage->RemoveColumns<FFeatureContextColumn>(WidgetRow);
		}
	}
}

void SFeatureOrchestratorPane::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	while (DirtyEffects.Num())
	{
		TArray<Signals::FEffect::FPtr, TInlineAllocator<4>> InlineDirtyEffects(DirtyEffects);
		DirtyEffects.Reset();

		for (const Signals::FEffect::FPtr& Effect : InlineDirtyEffects)
		{
			if (Effect.IsValid() && Effect->IsDirty())
			{
				Effect->Compute();
			}
		}
	}

	Flush();

	// Only drawn panes tick, so the pane drawn is the one whose menu bar the document tab shows.
	ClaimMenuBar();
}

void SFeatureOrchestratorPane::Flush()
{
	// Before anything below can rebuild the layout, so the user's change is known as theirs, and shows this frame.
	TabLayout->GetTabManager()->ReportPendingUserChange();

	// The space first: there is one to show as soon as one is available, and its layout is restored if it, or anything it
	// is computed from, changed. Then the tabs the features opened in it.
	SpaceModel->StartInBestSpace();
	if (ApplySpaceLayoutEffect.IsValid() && ApplySpaceLayoutEffect->IsDirty())
	{
		ApplySpaceLayoutEffect->Compute();
	}
	TabLayout->Flush();

	// The bar's top level is generated once, so it is generated again when what the features contribute changes.
	if (IsMenuBarClaimant() && BuiltMenuBarRevision != MenuModel->GetRevision())
	{
		BuildMenuBar();
	}
}

void SFeatureOrchestratorPane::CreateFeatureInstances(QueryHandle AllFeaturesQuery)
{
	using namespace Signals;

	const RelationTypeHandle UsingFeatureRelation = DataStorage->FindRelationType(UsingFeatureRelationName);
	if (UsingFeatureRelation == InvalidRelationTypeHandle)
	{
		return;
	}

	// Gather first so rows aren't created/modified while the query is iterating.
	TArray<TPair<RowHandle, TSharedPtr<IFeatureFactory>>> Factories;
	DataStorage->RunQuery(AllFeaturesQuery, Queries::CreateDirectQueryCallbackBinding(
		[&Factories](RowHandle FactoryRow, const FFeatureFactoryColumn& FactoryColumn)
		{
			// Right now, all (valid) feature factories are instanced.
			// In the future, some kind of feature factory filter could be applied.
			// This could be `IFeatureFactory::IsEverAvailable()` or something similar.
			if (FactoryColumn.Factory)
			{
				Factories.Emplace(FactoryRow, FactoryColumn.Factory);
			}
		}));

	const TWeakPtr<SFeatureOrchestratorPane> WeakPane = SharedThis(this);

	for (const TPair<RowHandle, TSharedPtr<IFeatureFactory>>& Pair : Factories)
	{
		const TSharedPtr<IFeatureFactory>& Factory = Pair.Value;
		const RowHandle RelationRow = DataStorage->CreateRelation(UsingFeatureRelation, WidgetRow, Pair.Key);

		/** The relation row tracks the status of the feature instance */
		DataStorage->AddColumn(RelationRow, FFeatureInstanceColumn
		{
			.Factory = Factory,
			.CalculatedAvailability = ComputedLambda([WeakPane, Factory]
			{
				const TSharedPtr<SFeatureOrchestratorPane> Pane = WeakPane.Pin();
				return Pane && Factory->IsAvailable(*Pane);
			}),
			.CalculatedContextualRelevancy = ComputedLambda([WeakPane, Factory]
			{
				const TSharedPtr<SFeatureOrchestratorPane> Pane = WeakPane.Pin();
				// TODO: ensure the current FeatureSpace allows the factory
				return Pane && Factory->IsContextuallyRelevant(*Pane);
			}),
		});
	}
}

void SFeatureOrchestratorPane::IntegrateFeatureFactories()
{
	using namespace Signals;

	RelationTypeHandle UsingFeatureRelation = DataStorage->FindRelationType(UsingFeatureRelationName);
	if (UsingFeatureRelation == InvalidRelationTypeHandle)
	{
		return;
	}
	
	DataStorage->ForEachRelationBySubject(UsingFeatureRelation, WidgetRow, [this](RowHandle RelationRow, RowHandle ObjectRow)
	{
		FFeatureInstanceColumn* Instance = DataStorage->GetColumn<FFeatureInstanceColumn>(RelationRow);
		if (!Instance || !Instance->Factory || !Instance->CalculatedAvailability || !Instance->CalculatedContextualRelevancy)
		{
			return;
		}
		
		FEffect::FPtr Effect = EffectLambda([
			RelationRow,
			WeakThis = SharedThis(this).ToWeakPtr()
		]{
			TSharedPtr<SFeatureOrchestratorPane> Pane = WeakThis.Pin();
			if (!Pane || !Pane->DataStorage)
			{
				return;
			}
			
			FFeatureInstanceColumn* Instance = Pane->DataStorage->GetColumn<FFeatureInstanceColumn>(RelationRow);
			if (!Instance || !Instance->Factory || !Instance->CalculatedAvailability || !Instance->CalculatedContextualRelevancy)
			{
				return;
			}
			
			IFeatureContext& FeatureContext = *Pane.Get();

			// The two computed signals are the only dependencies of this effect.
			const bool bDesiredAvailability = Instance->CalculatedAvailability->Get();
			const bool bDesiredContextualRelevancy = bDesiredAvailability && Instance->CalculatedContextualRelevancy->Get();

			// Signals read by the factories must not become dependencies of this effect.
			FUntrackScope Untracked;

			if (bDesiredAvailability && !Instance->bCurrentlyAvailable)
			{
				Instance->Factory->MakeAvailable(FeatureContext);
			}

			if (bDesiredContextualRelevancy != Instance->bCurrentlyContextuallyRelevant)
			{
				if (bDesiredContextualRelevancy)
				{
					Instance->Factory->ShowContextually(FeatureContext);
				}
				else
				{
					Instance->Factory->HideContextually(FeatureContext);
				}
			}
			
			if (!bDesiredAvailability && Instance->bCurrentlyAvailable)
			{
				Instance->Factory->RemoveAvailability(FeatureContext);
			}
			
			Instance->bCurrentlyAvailable = bDesiredAvailability;
			Instance->bCurrentlyContextuallyRelevant = bDesiredContextualRelevancy;
		});
		
		FeatureFactoryEffects.Add(RelationRow, Effect);
	});
	
	for (const auto& Pair : FeatureFactoryEffects)
	{
		if (Pair.Value->IsDirty())
		{
			Pair.Value->Compute();
		}
		Pair.Value->Subscribe(FSignalEvent::FDelegate::CreateSP(this, &SFeatureOrchestratorPane::OnEffectDirtied, Pair.Value.ToWeakPtr()));
	}
}

void SFeatureOrchestratorPane::OnEffectDirtied(TWeakPtr<Signals::FEffect> WeakEffect)
{
	if (Signals::FEffect::FPtr Effect = WeakEffect.Pin())
	{
		DirtyEffects.Add(Effect);
	}
}


void SFeatureOrchestratorPane::RemoveAllAvailability()
{
	// Taken first: removing a feature can dirty the effects, which must not run again for a pane that is going.
	const TMap<RowHandle, Signals::FEffect::FPtr> Effects = MoveTemp(FeatureFactoryEffects);
	FeatureFactoryEffects.Reset();
	DirtyEffects.Reset();

	Signals::FUntrackScope Untracked;
	for (const TPair<RowHandle, Signals::FEffect::FPtr>& Pair : Effects)
	{
		FFeatureInstanceColumn* Instance = DataStorage->GetColumn<FFeatureInstanceColumn>(Pair.Key);
		if (!Instance || !Instance->Factory)
		{
			continue;
		}

		if (Instance->bCurrentlyContextuallyRelevant)
		{
			Instance->Factory->HideContextually(*this);
			Instance->bCurrentlyContextuallyRelevant = false;
		}
		if (Instance->bCurrentlyAvailable)
		{
			Instance->Factory->RemoveAvailability(*this);
			Instance->bCurrentlyAvailable = false;
		}
	}
}

void SFeatureOrchestratorPane::AddContextObject(UObject* InObject)
{
	ContextStore->AddContextObject(InObject);
}

bool SFeatureOrchestratorPane::RemoveContextObject(UObject* InObject)
{
	return ContextStore->RemoveContextObject(InObject);
}

void SFeatureOrchestratorPane::RegisterTab(FTabRegistration Registration)
{
	TabLayout->RegisterTab(MoveTemp(Registration));
}

void SFeatureOrchestratorPane::UnregisterTab(FName TabId)
{
	TabLayout->UnregisterTab(TabId);
}

void SFeatureOrchestratorPane::OpenTab(FName TabId)
{
	TabLayout->OpenTab(TabId);
}

void SFeatureOrchestratorPane::CloseTab(FName TabId)
{
	TabLayout->CloseTab(TabId);
}

bool SFeatureOrchestratorPane::IsTabOpen(FName TabId) const
{
	return TabLayout->IsTabOpen(TabId);
}

IContextSignalRegistry& SFeatureOrchestratorPane::GetSignalRegistry() const
{
	return *ContextStore;
}

// Feature Spaces

void SFeatureOrchestratorPane::RegisterFeatureSpace(FFeatureSpaceDefinition Definition)
{
	SpaceModel->RegisterSpace(MoveTemp(Definition));
}

void SFeatureOrchestratorPane::UnregisterFeatureSpace(FName SpaceId, EFeatureSpaceLocation Location)
{
	SpaceModel->UnregisterSpace(SpaceId, Location);
}

FString SFeatureOrchestratorPane::MakeLayoutKey(const FTabManager::FLayout& Layout) const
{
	// A restore also places the registered tabs the layout doesn't name, so the same layout is restored again when they change.
	return Layout.ToString() + TEXT(" | ") + Private::JoinTabIds(RegisteredTabIds->Get());
}

void SFeatureOrchestratorPane::ApplySpaceLayout(const TSharedPtr<FTabManager::FLayout>& Layout)
{
	if (!Layout.IsValid())
	{
		return;
	}

	// The model computes the layout again whenever anything it reads changes, which is often to the same layout.
	const FString Key = MakeLayoutKey(*Layout);
	if (Key == AppliedLayoutKey)
	{
		return;
	}

	UE_LOGF(LogFeatureOrchestratorSpaces, Log, "Pane %p applies the layout of space '%ls'. Registered: [%ls]. Applied: [%ls].",
		this,
		*SpaceModel->GetActiveSpace()->Get().SpaceId.ToString(),
		*Private::JoinTabIds(RegisteredTabIds->Get()),
		*Private::DescribeTabStates(*Layout));

	// A copy: restoring adds to the layout it is given, and this one is the space model's.
	TabLayout->RestoreLayout(SpaceLayout::WithTabStates(*Layout, [](FName, ETabState::Type State) { return State; }));
	AppliedLayoutKey = Key;
}

void SFeatureOrchestratorPane::HandleLayoutChanged()
{
	if (bTearingDown)
	{
		return;
	}

	SpaceModel->SetActiveArrangement(*TabLayout->PersistLayout());

	// What the model wants now is what the user just arranged, which the tabs have already.
	if (const TSharedPtr<FTabManager::FLayout> Layout = SpaceModel->GetLayoutToApply()->Get())
	{
		AppliedLayoutKey = MakeLayoutKey(*Layout);
	}
}

void SFeatureOrchestratorPane::HandleRegisteredTabsChanged()
{
	if (bTearingDown)
	{
		return;
	}

	TSet<FName> TabIds;
	TabLayout->ForEachRegisteredTabId([&TabIds](FName TabId)
	{
		TabIds.Add(TabId);
	});
	RegisteredTabIds->Set(MoveTemp(TabIds));
}

void SFeatureOrchestratorPane::ShowSpacesInHost()
{
	if (HostShownSpaceModel.IsValid() && !bTearingDown && HostShownSpaceModel->Get() != SpaceModel)
	{
		HostShownSpaceModel->Set(SpaceModel);
	}
	if (HostShownMenuModel.IsValid() && !bTearingDown && HostShownMenuModel->Get() != MenuModel)
	{
		HostShownMenuModel->Set(TSharedPtr<FFeatureMenuModel>(MenuModel));
	}
}

void SFeatureOrchestratorPane::PopulateWindowMenu(UToolMenu* Menu)
{
	SpaceMenu::FillSpaces(Menu, SpaceModel.ToSharedRef());

	// The Window menu has no segments to right-click, so it keeps what can be done to the active space.
	const FFeatureSpaceRef Active = SpaceModel->GetActiveSpace()->Get();
	if (Active.IsSet())
	{
		SpaceMenu::FillSpaceActions(Menu, SpaceModel.ToSharedRef(), Active);
	}
}

TSharedRef<SWidget> SFeatureOrchestratorPane::MakeWindowMenu()
{
	// The editor's Window menu, listing this pane's tabs as the tab manager's, with a section of the orchestrator's own.
	static const FName MenuName("FeatureOrchestrator.WindowMenu");
	static const FName EditorWindowMenuName("MainFrame.MainMenu.Window");

	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus)
	{
		FMenuBuilder MenuBuilder(true, nullptr);
		TabLayout->GetTabManager()->PopulateLocalTabSpawnerMenu(MenuBuilder);
		return MenuBuilder.MakeWidget();
	}

	if (!ToolMenus->IsMenuRegistered(MenuName))
	{
		UToolMenu* Menu = ToolMenus->RegisterMenu(MenuName, ToolMenus->IsMenuRegistered(EditorWindowMenuName) ? EditorWindowMenuName : NAME_None);
		Menu->AddDynamicSection("FeatureOrchestrator", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			const UFeatureOrchestratorMenuContext* Context = InMenu->FindContext<UFeatureOrchestratorMenuContext>();
			if (const TSharedPtr<SFeatureOrchestratorPane> Pane = Context ? Context->Pane.Pin() : nullptr)
			{
				Pane->PopulateWindowMenu(InMenu);
			}
		}));
	}

	FToolMenuContext MenuContext;
	USlateTabManagerContext* TabManagerContext = NewObject<USlateTabManagerContext>();
	TabManagerContext->TabManager = TabLayout->GetTabManager();
	MenuContext.AddObject(TabManagerContext);

	UFeatureOrchestratorMenuContext* OrchestratorContext = NewObject<UFeatureOrchestratorMenuContext>();
	OrchestratorContext->Pane = SharedThis(this);
	OrchestratorContext->Menus = MenuModel;
	OrchestratorContext->MenuBarName = MenuBarName;
	MenuContext.AddObject(OrchestratorContext);

	return ToolMenus->GenerateWidget(MenuName, MenuContext);
}

// Menus

void SFeatureOrchestratorPane::RegisterMenuContribution(FMenuContribution Contribution)
{
	if (Contribution.ContributionId.IsNone() || Contribution.Location.IsNone())
	{
		return;
	}

	ExtendMenuWithContributions(Contribution.Location);
	MenuModel->Register(MoveTemp(Contribution));
}

void SFeatureOrchestratorPane::UnregisterMenuContribution(FName ContributionId)
{
	MenuModel->Unregister(ContributionId);
}

FToolMenuContext SFeatureOrchestratorPane::MakeMenuContext() const
{
	UFeatureOrchestratorMenuContext* OrchestratorContext = NewObject<UFeatureOrchestratorMenuContext>();
	OrchestratorContext->Menus = MenuModel;
	OrchestratorContext->Pane = ConstCastSharedRef<SFeatureOrchestratorPane>(SharedThis(this));
	OrchestratorContext->MenuBarName = MenuBarName;

	FToolMenuContext MenuContext;
	MenuContext.AddObject(OrchestratorContext);
	if (TabLayout.IsValid())
	{
		USlateTabManagerContext* TabManagerContext = NewObject<USlateTabManagerContext>();
		TabManagerContext->TabManager = TabLayout->GetTabManager();
		MenuContext.AddObject(TabManagerContext);
	}
	if (HostAddMenuContext)
	{
		HostAddMenuContext(MenuContext);
	}
	return MenuContext;
}

FToolMenuEntry SFeatureOrchestratorPane::MakeWindowMenuEntry() const
{
	const TWeakPtr<SFeatureOrchestratorPane> WeakThis = ConstCastSharedRef<SFeatureOrchestratorPane>(SharedThis(this));
	return FToolMenuEntry::InitSubMenu(
		WindowMenuName,
		LOCTEXT("WindowMenu", "Window"),
		LOCTEXT("WindowMenuToolTip", "The tabs and feature spaces of this editor"),
		FNewToolMenuChoice(FOnGetContent::CreateLambda([WeakThis]() -> TSharedRef<SWidget>
		{
			const TSharedPtr<SFeatureOrchestratorPane> This = WeakThis.Pin();
			return This ? This->MakeWindowMenu() : SNullWidget::NullWidget;
		})));
}

bool SFeatureOrchestratorPane::IsMenuBarClaimant() const
{
	return MenuHoist.IsValid() && MenuHoist->Claimant == this;
}

void SFeatureOrchestratorPane::ClaimMenuBar()
{
	if (!MenuHoist.IsValid())
	{
		return;
	}

	// A host that says which target it shows decides it: the pane of that target takes over as soon as the host navigates
	// to it, while the pane it navigated from may still be drawn, sliding out. Read outside any computation, so nothing
	// subscribes: this runs every tick.
	const bool bHostDecides = HostShownTarget.IsValid();
	if (bHostDecides && HostShownTarget->Get() != TargetRow)
	{
		return;
	}

	if (IsMenuBarClaimant())
	{
		MenuHoist->ClaimantFrame = GFrameCounter;
		return;
	}

	// Otherwise the claimant keeps the bar while it is drawn. One that wasn't drawn last frame is hidden, or gone.
	if (bHostDecides || MenuHoist->Claimant == nullptr || MenuHoist->ClaimantFrame + 1 < GFrameCounter)
	{
		// The pane shown before isn't any more, so the windows of its tabs go with it.
		if (const TSharedPtr<SFeatureOrchestratorPane> Previous = MenuHoist->ClaimantWeak.Pin())
		{
			Previous->TabLayout->GetTabManager()->SetActive(false);
		}

		MenuHoist->Claimant = this;
		MenuHoist->ClaimantWeak = SharedThis(this);
		MenuHoist->ClaimantFrame = GFrameCounter;
		BuildMenuBar();
		ShowSpacesInHost();

		TabLayout->GetTabManager()->SetActive(true);
	}
}

void SFeatureOrchestratorPane::BuildMenuBar()
{
	BuiltMenuBarRevision = MenuModel->GetRevision();

	const TSharedPtr<FTabManager> Manager = MenuHoist.IsValid() ? MenuHoist->Manager : nullptr;
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!Manager.IsValid() || !ToolMenus)
	{
		return;
	}

	// The bar is a ToolMenus menu bar, filled by the dynamic section that presents the features' contributions and the
	// pane's Window menu. Anyone else can extend it by its name.
	if (!ToolMenus->IsMenuRegistered(MenuBarName))
	{
		ToolMenus->RegisterMenu(MenuBarName, NAME_None, EMultiBoxType::MenuBar, false);
	}
	ExtendMenuWithContributions(MenuBarName);

	const TSharedRef<SWidget> MenuWidget = ToolMenus->GenerateWidget(MenuBarName, MakeMenuContext());
	Manager->SetAllowWindowMenuBar(true);
	if (MenuWidget != SNullWidget::NullWidget)
	{
		const TSharedRef<SMultiBoxWidget> MultiBoxWidget = StaticCastSharedRef<SMultiBoxWidget>(MenuWidget);
		const TSharedRef<FMultiBox> MultiBox = ConstCastSharedRef<FMultiBox>(MultiBoxWidget->GetMultiBox());
		SetHoistMenuBar(*MenuHoist, MultiBox, MultiBoxWidget);

		// Built in Tick, which Slate calls as it paints, after the window's prepass: the bar now in the window's title bar
		// would be arranged this frame with no desired sizes, and drawn collapsed for that frame. Measured here instead, at
		// the scale the window is prepassed at, which the title bar doesn't change.
		const TSharedPtr<SDockTab> PinnedOwnerTab = OwnerTab.Pin();
		const TSharedPtr<SWindow> Window = PinnedOwnerTab.IsValid() ? PinnedOwnerTab->GetParentWindow() : nullptr;
		if (Window.IsValid() && Window->GetNativeWindow().IsValid())
		{
			MenuWidget->SlatePrepass(FSlateApplication::Get().GetApplicationScale() * Window->GetNativeWindow()->GetDPIScaleFactor());
		}
	}
}

void SFeatureOrchestratorPane::SetHoistMenuBar(FMenuHoist& Hoist, const TSharedPtr<FMultiBox>& MultiBox, const TSharedPtr<SWidget>& Widget)
{
	if (Hoist.Manager.IsValid())
	{
		Hoist.Manager->SetMenuMultiBox(MultiBox, Widget);
	}

	Hoist.MenuMultiBox = MultiBox;
	Hoist.MenuWidget = Widget;
	Hoist.Panes.RemoveAll([](const TWeakPtr<SFeatureOrchestratorPane>& Pane) { return !Pane.IsValid(); });
	for (const TWeakPtr<SFeatureOrchestratorPane>& WeakPane : Hoist.Panes)
	{
		const TSharedPtr<SFeatureOrchestratorPane> Pane = WeakPane.Pin();
		if (Pane.IsValid() && Pane->TabLayout.IsValid())
		{
			const TSharedRef<FFeatureOrchestratorTabManager> PaneManager = Pane->TabLayout->GetTabManager();
			PaneManager->SetAllowWindowMenuBar(true);
			PaneManager->SetMenuMultiBox(MultiBox, Widget);
		}
	}
}

}

#undef LOCTEXT_NAMESPACE
