// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersMode.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "DataStorage/Features.h"
#include "DragAndDrop/ActorDragDropOp.h"
#include "DragAndDrop/TedsDragDropOp.h"
#include "DragAndDrop/TedsDragDropOpUtility.h"
#include "Editor.h"
#include "Editor/EditorEngineDelegates.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityProxyActor.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "InputCoreTypes.h"
#include "LevelEditorSubsystem.h"
#include "Operations/DragAndDrop/EntityUtilities.h"
#include "SSceneOutliner.h"
#include "SStreamingFiltersBrowser.h"
#include "SceneGraphUtil.h"
#include "SceneOutlinerDragDrop.h"
#include "SceneOutlinerFilters.h"
#include "SceneOutlinerMenuContext.h"
#include "ScopedTransaction.h"
#include "StreamingFiltersColumns.h"
#include "StreamingFiltersDragDropOp.h"
#include "StreamingFiltersEditorSettings.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersHierarchy.h"
#include "StreamingFiltersTreeItems.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "ToolMenus.h"
#include "UObject/UObjectGlobals.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

const FName FStreamingFiltersMode::ContextMenuBaseName(TEXT("StreamingFiltersOutliner.DefaultContextMenuBase"));
const FName FStreamingFiltersMode::ContextMenuName(TEXT("StreamingFiltersOutliner.DefaultContextMenu"));

namespace UE::StreamingFiltersEditor::Private
{
	using FPassThroughFilter = TSceneOutlinerPredicateFilter<FStreamingFilterTreeItem>;

	static UTypedElementSelectionSet* GetLevelEditorSelectionSet()
	{
		ULevelEditorSubsystem* LevelEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
		return LevelEditorSubsystem ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
	}

	static bool IsPlaying()
	{
		return GEditor && GEditor->PlayWorld;
	}

	static void FrameEntity(const verse::entity& Entity)
	{
		FBoxSphereBounds Bounds(ForceInitToZero);
		if (UE::SceneGraphUtil::GetEntityBounds(&Entity, Bounds))
		{
			GEditor->MoveViewportCamerasToBox(Bounds.GetBox(), /*bActiveViewportOnly*/ false);
		}
	}
}

FStreamingFiltersMode::FStreamingFiltersMode(SSceneOutliner* InSceneOutliner, SStreamingFiltersBrowser* InBrowser)
	: ISceneOutlinerMode(InSceneOutliner)
	, Browser(InBrowser)
{
	using namespace UE::StreamingFiltersEditor::Private;

	const UStreamingFiltersEditorSettings* Settings = GetDefault<UStreamingFiltersEditorSettings>();
	bHideEntities = Settings->bHideEntities;
	bShowOnlySelected = Settings->bShowOnlySelected;
	bHighlightSelected = Settings->bHighlightSelected;

	// The filters only carry the toggle state: the hierarchy decides which rows exist, as in the actor Data Layers Outliner.
	auto CreatePassThroughFilter = []()
	{
		return MakeShared<FPassThroughFilter>(FStreamingFilterTreeItem::FFilterPredicate::CreateStatic([](const ISceneOutlinerTreeItem&) { return true; }), FSceneOutlinerFilter::EDefaultBehaviour::Pass);
	};

	FSceneOutlinerFilterInfo ShowOnlySelectedInfo(LOCTEXT("ToggleShowOnlySelected", "Only Selected"), LOCTEXT("ToggleShowOnlySelectedToolTip", "When enabled, only displays the entities that are currently selected, and the filters they list."), bShowOnlySelected, FCreateSceneOutlinerFilter::CreateLambda(CreatePassThroughFilter));
	ShowOnlySelectedInfo.OnToggle().AddLambda([this](bool bIsActive)
	{
		UStreamingFiltersEditorSettings* MutableSettings = GetMutableDefault<UStreamingFiltersEditorSettings>();
		MutableSettings->bShowOnlySelected = bShowOnlySelected = bIsActive;
		MutableSettings->SaveConfig();
		if (FStreamingFiltersHierarchy* FiltersHierarchy = static_cast<FStreamingFiltersHierarchy*>(Hierarchy.Get()))
		{
			FiltersHierarchy->SetShowOnlySelected(bIsActive);
		}
		SceneOutliner->FullRefresh();
	});
	FilterInfoMap.Add(TEXT("ShowOnlySelected"), ShowOnlySelectedInfo);

	FSceneOutlinerFilterInfo HideEntitiesInfo(LOCTEXT("ToggleHideEntities", "Hide Entities"), LOCTEXT("ToggleHideEntitiesToolTip", "When enabled, hides the entities listed under each filter."), bHideEntities, FCreateSceneOutlinerFilter::CreateLambda(CreatePassThroughFilter));
	HideEntitiesInfo.OnToggle().AddLambda([this](bool bIsActive)
	{
		UStreamingFiltersEditorSettings* MutableSettings = GetMutableDefault<UStreamingFiltersEditorSettings>();
		MutableSettings->bHideEntities = bHideEntities = bIsActive;
		MutableSettings->SaveConfig();
		Rebuild();
		SceneOutliner->FullRefresh();
	});
	FilterInfoMap.Add(TEXT("HideEntities"), HideEntitiesInfo);

	if (UTypedElementSelectionSet* SelectionSet = GetLevelEditorSelectionSet())
	{
		WatchedSelectionSet = SelectionSet;
		SelectionChangedHandle = SelectionSet->OnChanged().AddRaw(this, &FStreamingFiltersMode::OnLevelSelectionChanged);
	}
	FCoreUObjectDelegates::PostLoadMapWithWorld.AddRaw(this, &FStreamingFiltersMode::OnPostLoadMapWithWorld);
	// Entering and leaving play changes what can be edited (the remove buttons) and shows the runtime states.
	UE::Editor::PIE::OnPostStarted.AddRaw(this, &FStreamingFiltersMode::OnPlaySessionChanged);
	UE::Editor::PIE::OnEnd.AddRaw(this, &FStreamingFiltersMode::OnPlaySessionChanged);

	Rebuild();
	const_cast<FSharedSceneOutlinerData&>(SceneOutliner->GetSharedData()).CustomDelete = FCustomSceneOutlinerDeleteDelegate::CreateRaw(this, &FStreamingFiltersMode::DeleteItems);
}

FStreamingFiltersMode::~FStreamingFiltersMode()
{
	UE::Editor::PIE::OnEnd.RemoveAll(this);
	UE::Editor::PIE::OnPostStarted.RemoveAll(this);
	FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
	if (UTypedElementSelectionSet* SelectionSet = WatchedSelectionSet.Get())
	{
		SelectionSet->OnChanged().Remove(SelectionChangedHandle);
	}
}

void FStreamingFiltersMode::Rebuild()
{
	FilteredFilterCount = 0;
	Hierarchy = CreateHierarchy();

	// Same rule as the actor outliner: the per-entity remove button only exists where entities are shown and editable.
	SceneOutliner->SetColumnVisibility(FStreamingFiltersRemoveButtonColumn::GetID(), !bHideEntities && !UE::StreamingFiltersEditor::Private::IsPlaying());
}

TUniquePtr<ISceneOutlinerHierarchy> FStreamingFiltersMode::CreateHierarchy()
{
	TUniquePtr<FStreamingFiltersHierarchy> FiltersHierarchy = FStreamingFiltersHierarchy::Create(this);
	FiltersHierarchy->SetShowEntities(!bHideEntities);
	FiltersHierarchy->SetShowOnlySelected(bShowOnlySelected);
	FiltersHierarchy->SetHighlightSelected(bHighlightSelected);
	return FiltersHierarchy;
}

int32 FStreamingFiltersMode::GetTypeSortPriority(const ISceneOutlinerTreeItem& Item) const
{
	if (Item.IsA<FStreamingFilterTreeItem>())
	{
		return static_cast<int32>(EItemSortOrder::Filter);
	}
	if (Item.IsA<FStreamingFilterMemberTreeItem>())
	{
		return static_cast<int32>(EItemSortOrder::Member);
	}
	return static_cast<int32>(EItemSortOrder::Entity);
}

void FStreamingFiltersMode::OnItemSelectionChanged(FSceneOutlinerTreeItemPtr TreeItem, ESelectInfo::Type SelectionType, const FSceneOutlinerItemSelection& Selection)
{
	if (Browser)
	{
		Browser->OnFilterSelectionChanged(GetSelectedFilterClasses());
	}
}

void FStreamingFiltersMode::OnItemPassesFilters(const ISceneOutlinerTreeItem& Item)
{
	if (Item.IsA<FStreamingFilterTreeItem>())
	{
		++FilteredFilterCount;
	}
}

FText FStreamingFiltersMode::GetStatusText() const
{
	const int32 SelectedFilterCount = SceneOutliner->GetSelection().Num<FStreamingFilterTreeItem>();
	if (!SceneOutliner->IsTextFilterActive())
	{
		return (SelectedFilterCount == 0)
			? FText::Format(LOCTEXT("ShowingAllFiltersFmt", "{0} filters"), FText::AsNumber(FilteredFilterCount))
			: FText::Format(LOCTEXT("ShowingAllFiltersSelectedFmt", "{0} filters ({1} selected)"), FText::AsNumber(FilteredFilterCount), FText::AsNumber(SelectedFilterCount));
	}
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	const int32 TotalFilterCount = Subsystem ? Subsystem->GetFilterClasses().Num() : 0;
	if (FilteredFilterCount == 0)
	{
		return FText::Format(LOCTEXT("ShowingNoFiltersFmt", "No matching filters ({0} total)"), FText::AsNumber(TotalFilterCount));
	}
	return (SelectedFilterCount != 0)
		? FText::Format(LOCTEXT("ShowingSomeFiltersSelectedFmt", "Showing {0} of {1} filters ({2} selected)"), FText::AsNumber(FilteredFilterCount), FText::AsNumber(TotalFilterCount), FText::AsNumber(SelectedFilterCount))
		: FText::Format(LOCTEXT("ShowingSomeFiltersFmt", "Showing {0} of {1} filters"), FText::AsNumber(FilteredFilterCount), FText::AsNumber(TotalFilterCount));
}

FSlateColor FStreamingFiltersMode::GetStatusTextColor() const
{
	return FSlateColor::UseForeground();
}

TArray<UClass*> FStreamingFiltersMode::GetSelectedFilterClasses() const
{
	TArray<UClass*> FilterClasses;
	SceneOutliner->GetSelection().ForEachItem<FStreamingFilterTreeItem>([&FilterClasses](const FStreamingFilterTreeItem& Item)
	{
		if (UClass* FilterClass = Item.GetFilterClass())
		{
			FilterClasses.AddUnique(FilterClass);
		}
	});
	return FilterClasses;
}

TArray<verse::entity*> FStreamingFiltersMode::GetSelectedEntityRowEntities() const
{
	TArray<verse::entity*> Entities;
	SceneOutliner->GetSelection().ForEachItem<FStreamingFilterEntityTreeItem>([&Entities](const FStreamingFilterEntityTreeItem& Item)
	{
		if (verse::entity* Entity = Item.GetEntity())
		{
			Entities.AddUnique(Entity);
		}
	});
	return Entities;
}

void FStreamingFiltersMode::OnItemDoubleClick(FSceneOutlinerTreeItemPtr Item)
{
	const FStreamingFilterEntityTreeItem* EntityItem = Item ? Item->CastTo<FStreamingFilterEntityTreeItem>() : nullptr;
	verse::entity* Entity = EntityItem ? EntityItem->GetEntity() : nullptr;
	UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (Entity && Subsystem)
	{
		Subsystem->SetSelectedEntities({ Entity });
		UE::StreamingFiltersEditor::Private::FrameEntity(*Entity);
	}
}

FReply FStreamingFiltersMode::OnKeyDown(const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::F5)
	{
		SceneOutliner->FullRefresh();
		return FReply::Handled();
	}
	if (InKeyEvent.GetKey() == EKeys::Delete || InKeyEvent.GetKey() == EKeys::BackSpace)
	{
		DeleteItems(SceneOutliner->GetSelection().SelectedItems);
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

void FStreamingFiltersMode::DeleteItems(const TArray<TWeakPtr<ISceneOutlinerTreeItem>>& Items)
{
	UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (!Subsystem || UE::StreamingFiltersEditor::Private::IsPlaying())
	{
		return;
	}

	// Only entity rows can be deleted: deleting a filter would mean editing Verse.
	TArray<UStreamingFiltersEditorSubsystem::FEntityFilterPair> Pairs;
	for (const TWeakPtr<ISceneOutlinerTreeItem>& WeakItem : Items)
	{
		const TSharedPtr<ISceneOutlinerTreeItem> Item = WeakItem.Pin();
		const FStreamingFilterEntityTreeItem* EntityItem = Item ? Item->CastTo<FStreamingFilterEntityTreeItem>() : nullptr;
		if (EntityItem && EntityItem->GetEntity() && EntityItem->GetFilterClass() && EntityItem->CanInteract())
		{
			Pairs.AddUnique({ EntityItem->GetEntity(), EntityItem->GetFilterClass() });
		}
	}
	Subsystem->RemoveEntityFilterPairs(Pairs);
}

void FStreamingFiltersMode::OnLevelSelectionChanged(const UTypedElementSelectionSet* SelectionSet)
{
	if (bShowOnlySelected || bHighlightSelected)
	{
		SceneOutliner->FullRefresh();
	}
}

void FStreamingFiltersMode::OnPostLoadMapWithWorld(UWorld* World)
{
	SceneOutliner->FullRefresh();
}

void FStreamingFiltersMode::OnPlaySessionChanged(bool bIsSimulating)
{
	Rebuild();
	SceneOutliner->FullRefresh();
}

void FStreamingFiltersMode::InitializeViewMenuExtender(TSharedPtr<FExtender> Extender)
{
	Extender->AddMenuExtension(SceneOutliner::ExtensionHooks::Show, EExtensionHook::After, nullptr, FMenuExtensionDelegate::CreateLambda([this](FMenuBuilder& MenuBuilder)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ToggleHighlightSelected", "Highlight Selected"),
			LOCTEXT("ToggleHighlightSelectedToolTip", "When enabled, highlights the filters listed by the entities that are currently selected."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda([this]()
				{
					UStreamingFiltersEditorSettings* MutableSettings = GetMutableDefault<UStreamingFiltersEditorSettings>();
					MutableSettings->bHighlightSelected = bHighlightSelected = !bHighlightSelected;
					MutableSettings->SaveConfig();
					if (FStreamingFiltersHierarchy* FiltersHierarchy = static_cast<FStreamingFiltersHierarchy*>(Hierarchy.Get()))
					{
						FiltersHierarchy->SetHighlightSelected(bHighlightSelected);
					}
					SceneOutliner->FullRefresh();
				}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda([this]() { return bHighlightSelected; })),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}));
}

void FStreamingFiltersMode::RegisterContextMenu()
{
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus->IsMenuRegistered(ContextMenuBaseName))
	{
		UToolMenu* Menu = ToolMenus->RegisterMenu(ContextMenuBaseName);
		Menu->AddDynamicSection("StreamingFiltersDynamicSection", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			const USceneOutlinerMenuContext* Context = InMenu->FindContext<USceneOutlinerMenuContext>();
			UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
			if (!Context || !Context->SceneOutliner.IsValid() || !Subsystem)
			{
				return;
			}

			SSceneOutliner* SceneOutliner = Context->SceneOutliner.Pin().Get();
			const FStreamingFiltersMode* Mode = static_cast<const FStreamingFiltersMode*>(SceneOutliner->GetMode());
			const TArray<UClass*> SelectedFilters = Mode->GetSelectedFilterClasses();
			const TArray<verse::entity*> SelectedEntityRows = Mode->GetSelectedEntityRowEntities();
			const bool bIsPlaying = UE::StreamingFiltersEditor::Private::IsPlaying();
			const bool bCanEditSelectedEntities = !bIsPlaying && Subsystem->CanEditSelectedEntities();
			const bool bHasFilters = !Subsystem->GetFilterClasses().IsEmpty();
			static const FText NonEditableSelectionText = LOCTEXT("SelectionContainsNonEditableEntities", "Selection contains entities whose filters come from a prefab, or no entity is selected");

			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilters", LOCTEXT("StreamingFiltersSection", "Streaming Filters"));

				Section.AddMenuEntry("AddSelectedEntitiesToSelectedFilters",
					LOCTEXT("AddSelectedEntitiesToSelectedFilters", "Add Selected Entities to Selected Filters"),
					bCanEditSelectedEntities ? FText::GetEmpty() : NonEditableSelectionText,
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "DataLayerBrowser.AddSelection"),
					FUIAction(
						FExecuteAction::CreateLambda([SelectedFilters]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								const TArray<verse::entity*> SelectedEntities(ActionSubsystem->GetSelectedEntities());
								ActionSubsystem->AddFiltersToEntities(SelectedEntities, SelectedFilters);
							}
						}),
						FCanExecuteAction::CreateLambda([SelectedFilters, bCanEditSelectedEntities]() { return !SelectedFilters.IsEmpty() && bCanEditSelectedEntities; })));

				if (!SelectedEntityRows.IsEmpty() && !bIsPlaying)
				{
					Section.AddSubMenu("AddSelectedEntitiesTo",
						LOCTEXT("AddSelectedEntitiesTo", "Add Selected Entities To"),
						FText::GetEmpty(),
						FNewToolMenuDelegate::CreateLambda([SelectedEntityRows](UToolMenu* SubMenu)
						{
							UStreamingFiltersEditorSubsystem* PickerSubsystem = UStreamingFiltersEditorSubsystem::Get();
							if (!PickerSubsystem)
							{
								return;
							}
							FToolMenuSection& PickerSection = SubMenu->AddSection("Filters", LOCTEXT("FiltersPickerSection", "Filters"));
							for (UClass* FilterClass : PickerSubsystem->GetFilterClasses())
							{
								const TWeakObjectPtr<UClass> WeakFilterClass = FilterClass;
								PickerSection.AddMenuEntry(FilterClass->GetFName(),
									FText::FromString(UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass)),
									FText::FromString(UStreamingFiltersEditorSubsystem::GetFilterPath(FilterClass)),
									FSlateIcon(FAppStyle::GetAppStyleSetName(), "DataLayer.Runtime"),
									FUIAction(FExecuteAction::CreateLambda([SelectedEntityRows, WeakFilterClass]()
									{
										UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get();
										if (ActionSubsystem && WeakFilterClass.IsValid())
										{
											ActionSubsystem->AddFiltersToEntities(SelectedEntityRows, { WeakFilterClass.Get() });
										}
									})));
							}
						}),
						false,
						FSlateIcon(FAppStyle::GetAppStyleSetName(), "DataLayerBrowser.AddSelection"));
				}

				Section.AddMenuEntry("RemoveSelectedEntitiesFromSelectedFilters",
					LOCTEXT("RemoveSelectedEntitiesFromSelectedFilters", "Remove Selected Entities from Selected Filters"),
					bCanEditSelectedEntities ? FText::GetEmpty() : NonEditableSelectionText,
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "DataLayerBrowser.RemoveSelection"),
					FUIAction(
						FExecuteAction::CreateLambda([SelectedFilters]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								const TArray<verse::entity*> SelectedEntities(ActionSubsystem->GetSelectedEntities());
								ActionSubsystem->RemoveFiltersFromEntities(SelectedEntities, SelectedFilters);
							}
						}),
						FCanExecuteAction::CreateLambda([SelectedFilters, bCanEditSelectedEntities]() { return !SelectedFilters.IsEmpty() && bCanEditSelectedEntities; })));
			}

			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterSelection", LOCTEXT("SelectionSection", "Selection"));

				auto AddSelectionEntry = [&Section, &SelectedFilters](FName Name, const FText& Label, FName Icon, bool bSelect, bool bClearFirst)
				{
					Section.AddMenuEntry(Name, Label, FText::GetEmpty(), FSlateIcon(FAppStyle::GetAppStyleSetName(), Icon),
						FUIAction(
							FExecuteAction::CreateLambda([SelectedFilters, bSelect, bClearFirst]()
							{
								if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
								{
									ActionSubsystem->SelectEntitiesInFilters(SelectedFilters, bSelect, bClearFirst);
								}
							}),
							FCanExecuteAction::CreateLambda([SelectedFilters]() { return !SelectedFilters.IsEmpty(); })));
				};
				AddSelectionEntry("SelectEntitiesInFilters", LOCTEXT("SelectEntitiesInFilters", "Select Entities in Filters"), "GenericCommands.SelectAll", /*bSelect*/ true, /*bClearFirst*/ true);
				AddSelectionEntry("AddEntitiesToSelection", LOCTEXT("AddEntitiesToSelection", "Add Entities in Filters to Selection"), "Icons.Merge", /*bSelect*/ true, /*bClearFirst*/ false);
				AddSelectionEntry("DeselectEntities", LOCTEXT("DeselectEntities", "Deselect Entities in Filters"), "Icons.XCircle", /*bSelect*/ false, /*bClearFirst*/ false);
			}

			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterExpansion", LOCTEXT("ExpansionSection", "Expansion"));
				Section.AddMenuEntry("CollapseAllFilters", LOCTEXT("CollapseAllFilters", "Collapse All Filters"), FText::GetEmpty(), FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.ChevronUp"),
					FUIAction(
						FExecuteAction::CreateLambda([SceneOutliner]() { SceneOutliner->CollapseAll(); }),
						FCanExecuteAction::CreateLambda([SelectedFilters]() { return !SelectedFilters.IsEmpty(); })));
				Section.AddMenuEntry("ExpandAllFilters", LOCTEXT("ExpandAllFilters", "Expand All Filters"), FText::GetEmpty(), FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.ChevronDown"),
					FUIAction(
						FExecuteAction::CreateLambda([SceneOutliner]() { SceneOutliner->ExpandAll(); }),
						FCanExecuteAction::CreateLambda([SelectedFilters]() { return !SelectedFilters.IsEmpty(); })));
			}

			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterVisibility", LOCTEXT("VisibilitySection", "Visibility"));
				Section.AddMenuEntry("MakeAllFiltersVisible", LOCTEXT("MakeAllFiltersVisible", "Make All Filters Visible"), FText::GetEmpty(), FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Visible"),
					FUIAction(
						FExecuteAction::CreateLambda([]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								ActionSubsystem->MakeAllFiltersVisible();
							}
						}),
						FCanExecuteAction::CreateLambda([bHasFilters]() { return bHasFilters; })));
			}

			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterEntityEditorContext", LOCTEXT("EntityEditorContextSection", "Entity Editor Context"));
				Section.AddMenuEntry("MakeCurrentStreamingFilters", LOCTEXT("MakeCurrentStreamingFilters", "Make Current Streaming Filter(s)"),
					LOCTEXT("MakeCurrentStreamingFiltersToolTip", "Entities created in the level are added to the current streaming filters."),
					FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "Icons.Check"),
					FUIAction(
						FExecuteAction::CreateLambda([SelectedFilters]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								ActionSubsystem->AddCurrentFilters(SelectedFilters);
							}
						}),
						FCanExecuteAction::CreateLambda([SelectedFilters, bIsPlaying]()
						{
							const UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get();
							return !bIsPlaying && ActionSubsystem && Algo::AnyOf(SelectedFilters, [ActionSubsystem](const UClass* FilterClass) { return !ActionSubsystem->IsFilterCurrent(FilterClass); });
						})));
				Section.AddMenuEntry("RemoveCurrentStreamingFilters", LOCTEXT("RemoveCurrentStreamingFilters", "Remove Current Streaming Filter(s)"),
					LOCTEXT("RemoveCurrentStreamingFiltersToolTip", "The selected filters are no longer current."),
					FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "Icons.X"),
					FUIAction(
						FExecuteAction::CreateLambda([SelectedFilters]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								ActionSubsystem->RemoveCurrentFilters(SelectedFilters);
							}
						}),
						FCanExecuteAction::CreateLambda([SelectedFilters, bIsPlaying]()
						{
							const UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get();
							return !bIsPlaying && ActionSubsystem && Algo::AnyOf(SelectedFilters, [ActionSubsystem](const UClass* FilterClass) { return ActionSubsystem->IsFilterCurrent(FilterClass); });
						})));
				Section.AddMenuEntry("ClearCurrentStreamingFilters", LOCTEXT("ClearCurrentStreamingFilters", "Clear Current Streaming Filter(s)"),
					LOCTEXT("ClearCurrentStreamingFiltersToolTip", "No filter is current anymore."),
					FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "Icons.Delete"),
					FUIAction(
						FExecuteAction::CreateLambda([]()
						{
							if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								ActionSubsystem->ClearCurrentFilters();
							}
						}),
						FCanExecuteAction::CreateLambda([bIsPlaying]()
						{
							const UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get();
							return !bIsPlaying && ActionSubsystem && ActionSubsystem->HasCurrentFilters();
						})));
			}

			{
				// The actor outliner's "Asset Options" place: a filter has no asset, its definition is its Verse code.
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterVerse", LOCTEXT("VerseSection", "Verse"));
				Section.AddMenuEntry("OpenVerseClass", LOCTEXT("OpenVerseClass", "Open Verse Class"),
					LOCTEXT("OpenVerseClassToolTip", "Open the Verse code that declares the selected filters."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "SystemWideCommands.FindInContentBrowser"),
					FUIAction(
						FExecuteAction::CreateLambda([SelectedFilters]()
						{
							if (const UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
							{
								for (const UClass* FilterClass : SelectedFilters)
								{
									if (ActionSubsystem->CanOpenFilterVerseClass(FilterClass))
									{
										ActionSubsystem->OpenFilterVerseClass(FilterClass);
									}
								}
							}
						}),
						FCanExecuteAction::CreateLambda([SelectedFilters]()
						{
							const UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get();
							return ActionSubsystem && Algo::AnyOf(SelectedFilters, [ActionSubsystem](const UClass* FilterClass) { return ActionSubsystem->CanOpenFilterVerseClass(FilterClass); });
						})));
			}

			// Play: the state of gameplay data layers can be set while the session runs. Runtime state, so not undoable.
			const bool bAllSelectedAreGameplayLayers = !SelectedFilters.IsEmpty() && Algo::AllOf(SelectedFilters, [](const UClass* FilterClass) { return UStreamingFiltersEditorSubsystem::IsGameplayDataLayer(FilterClass); });
			if (bIsPlaying && bAllSelectedAreGameplayLayers)
			{
				FToolMenuSection& Section = InMenu->AddSection("StreamingFilterPlay", LOCTEXT("PlaySection", "Play"));
				Section.AddSubMenu("SetDataLayerState", LOCTEXT("SetDataLayerState", "Set State"), LOCTEXT("SetDataLayerStateToolTip", "Sets the state of the selected gameplay data layers in the running session."),
					FNewToolMenuDelegate::CreateLambda([SelectedFilters](UToolMenu* SubMenu)
					{
						FToolMenuSection& StateSection = SubMenu->AddSection("States");
						auto AddStateEntry = [&StateSection, &SelectedFilters](FName Name, const FText& Label, EGameplayDataLayerState State)
						{
							StateSection.AddMenuEntry(Name, Label, FText::GetEmpty(), FSlateIcon(),
								FUIAction(FExecuteAction::CreateLambda([SelectedFilters, State]()
								{
									if (UStreamingFiltersEditorSubsystem* ActionSubsystem = UStreamingFiltersEditorSubsystem::Get())
									{
										for (UClass* FilterClass : SelectedFilters)
										{
											ActionSubsystem->SetGameplayDataLayerState(FilterClass, State);
										}
									}
								})));
						};
						AddStateEntry("Unloaded", LOCTEXT("StateUnloaded", "Unloaded"), EGameplayDataLayerState::Unloaded);
						AddStateEntry("Loaded", LOCTEXT("StateLoaded", "Loaded"), EGameplayDataLayerState::Loaded);
						AddStateEntry("Activated", LOCTEXT("StateActivated", "Activated"), EGameplayDataLayerState::Activated);
					}));
			}
		}));
	}

	if (!ToolMenus->IsMenuRegistered(ContextMenuName))
	{
		ToolMenus->RegisterMenu(ContextMenuName, ContextMenuBaseName);
	}
}

TSharedPtr<SWidget> FStreamingFiltersMode::CreateContextMenu()
{
	RegisterContextMenu();

	const FSceneOutlinerItemSelection ItemSelection(SceneOutliner->GetSelection());
	USceneOutlinerMenuContext* ContextObject = NewObject<USceneOutlinerMenuContext>();
	ContextObject->SceneOutliner = StaticCastSharedRef<SSceneOutliner>(SceneOutliner->AsShared());
	ContextObject->bShowParentTree = SceneOutliner->GetSharedData().bShowParentTree;
	ContextObject->NumSelectedItems = ItemSelection.Num();
	FToolMenuContext Context(ContextObject);

	FName MenuName = ContextMenuName;
	SceneOutliner->GetSharedData().ModifyContextMenu.ExecuteIfBound(MenuName, Context);

	UToolMenus* ToolMenus = UToolMenus::Get();
	UToolMenu* Menu = ToolMenus->GenerateMenu(MenuName, Context);
	for (const FToolMenuSection& Section : Menu->Sections)
	{
		if (Section.Blocks.Num() > 0)
		{
			return ToolMenus->GenerateWidget(Menu);
		}
	}
	return nullptr;
}

TArray<verse::entity*> FStreamingFiltersMode::GetEntitiesFromOperation(const FDragDropOperation& Operation) const
{
	using namespace UE::Editor::DataStorage;

	TArray<verse::entity*> Entities;
	if (Operation.IsOfType<FStreamingFilterEntityMoveDragDropOp>())
	{
		for (const FStreamingFilterEntityMoveDragDropOp::FMoveElement& Element : static_cast<const FStreamingFilterEntityMoveDragDropOp&>(Operation).Elements)
		{
			if (verse::entity* Entity = Element.Key.Get())
			{
				Entities.AddUnique(Entity);
			}
		}
		return Entities;
	}

	// Entities dragged from the Scene Graph outliner or the viewport arrive as TEDS rows, or as their proxy actors.
	if (const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		FRowHandleArray Rows;
		DragAndDrop::GetRowsFromData(Rows, Operation);
		for (RowHandle Row : Rows.GetRows())
		{
			if (verse::entity* Entity = Operations::Utilities::GetEntityFromRow(*Storage, Row))
			{
				Entities.AddUnique(Entity);
			}
		}
	}

	auto AddProxyActorEntities = [&Entities](const FActorDragDropOp& ActorOperation)
	{
		for (const TWeakObjectPtr<AActor>& Actor : ActorOperation.Actors)
		{
			if (const AEntityProxyActor* ProxyActor = Cast<AEntityProxyActor>(Actor.Get()))
			{
				if (verse::entity* Entity = ProxyActor->GetEntity())
				{
					Entities.AddUnique(Entity);
				}
			}
		}
	};
	if (Operation.IsOfType<FActorDragDropOp>())
	{
		AddProxyActorEntities(static_cast<const FActorDragDropOp&>(Operation));
	}
	else if (Operation.IsOfType<FSceneOutlinerDragDropOp>())
	{
		if (const TSharedPtr<const FActorDragDropOp> ActorSubOperation = static_cast<const FSceneOutlinerDragDropOp&>(Operation).GetSubOp<FActorDragDropOp>())
		{
			AddProxyActorEntities(*ActorSubOperation);
		}
	}
	return Entities;
}

bool FStreamingFiltersMode::ParseDragDrop(FSceneOutlinerDragDropPayload& OutPayload, const FDragDropOperation& Operation) const
{
	return !GetEntitiesFromOperation(Operation).IsEmpty();
}

FSceneOutlinerDragValidationInfo FStreamingFiltersMode::ValidateDrop(const ISceneOutlinerTreeItem& DropTarget, const FSceneOutlinerDragDropPayload& Payload) const
{
	const FStreamingFilterTreeItem* FilterItem = DropTarget.CastTo<FStreamingFilterTreeItem>();
	const UClass* TargetFilter = FilterItem ? FilterItem->GetFilterClass() : nullptr;
	if (!TargetFilter || UE::StreamingFiltersEditor::Private::IsPlaying())
	{
		return FSceneOutlinerDragValidationInfo(ESceneOutlinerDropCompatibility::IncompatibleGeneric, FText::GetEmpty());
	}

	const bool bIsMove = Payload.SourceOperation.IsOfType<FStreamingFilterEntityMoveDragDropOp>();
	const TArray<verse::entity*> Entities = GetEntitiesFromOperation(Payload.SourceOperation);
	const FText FilterName = FText::FromString(UStreamingFiltersEditorSubsystem::GetFilterDisplayName(TargetFilter));
	if (!Algo::AllOf(Entities, [](const verse::entity* Entity) { return UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*Entity); }))
	{
		return FSceneOutlinerDragValidationInfo(ESceneOutlinerDropCompatibility::IncompatibleGeneric,
			FText::Format(LOCTEXT("CantAssignEntities", "Can't {0} entities to filter \"{1}\": some of their filters come from a prefab"), bIsMove ? LOCTEXT("MoveVerb", "move") : LOCTEXT("AssignVerb", "assign"), FilterName));
	}

	if (!bIsMove && GetSelectedFilterClasses().Num() > 1 && SceneOutliner->GetTree().IsItemSelected(const_cast<ISceneOutlinerTreeItem&>(DropTarget).AsShared()))
	{
		return FSceneOutlinerDragValidationInfo(ESceneOutlinerDropCompatibility::Compatible, LOCTEXT("AssignToSelectedFilters", "Assign to Selected Filters"));
	}
	return FSceneOutlinerDragValidationInfo(ESceneOutlinerDropCompatibility::Compatible,
		FText::Format(LOCTEXT("MoveOrAssignToFilter", "{0} to filter \"{1}\""), bIsMove ? LOCTEXT("MoveVerbCapital", "Move") : LOCTEXT("AssignVerbCapital", "Assign"), FilterName));
}

void FStreamingFiltersMode::OnDrop(ISceneOutlinerTreeItem& DropTarget, const FSceneOutlinerDragDropPayload& Payload, const FSceneOutlinerDragValidationInfo& ValidationInfo) const
{
	UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	const FStreamingFilterTreeItem* FilterItem = DropTarget.CastTo<FStreamingFilterTreeItem>();
	UClass* TargetFilter = FilterItem ? FilterItem->GetFilterClass() : nullptr;
	if (!Subsystem || !TargetFilter)
	{
		return;
	}

	if (Payload.SourceOperation.IsOfType<FStreamingFilterEntityMoveDragDropOp>())
	{
		TArray<UStreamingFiltersEditorSubsystem::FEntityFilterPair> Pairs;
		for (const FStreamingFilterEntityMoveDragDropOp::FMoveElement& Element : static_cast<const FStreamingFilterEntityMoveDragDropOp&>(Payload.SourceOperation).Elements)
		{
			if (Element.Key.IsValid() && Element.Value.IsValid())
			{
				Pairs.AddUnique({ Element.Key.Get(), Element.Value.Get() });
			}
		}
		Subsystem->MoveEntityFilterPairs(Pairs, TargetFilter);
		return;
	}

	const TArray<verse::entity*> Entities = GetEntitiesFromOperation(Payload.SourceOperation);
	TArray<UClass*> TargetFilters = { TargetFilter };
	if (SceneOutliner->GetTree().IsItemSelected(DropTarget.AsShared()))
	{
		const TArray<UClass*> SelectedFilters = GetSelectedFilterClasses();
		if (SelectedFilters.Num() > 1)
		{
			TargetFilters = SelectedFilters;
		}
	}
	Subsystem->AddFiltersToEntities(Entities, TargetFilters);
}

TSharedPtr<FDragDropOperation> FStreamingFiltersMode::CreateDragDropOperation(const FPointerEvent& MouseEvent, const TArray<FSceneOutlinerTreeItemPtr>& InTreeItems) const
{
	using namespace UE::Editor::DataStorage;

	// Only entity rows can be dragged: filter rows have no parent to move to and no other widget takes them.
	TArray<const FStreamingFilterEntityTreeItem*> EntityItems;
	for (const FSceneOutlinerTreeItemPtr& Item : InTreeItems)
	{
		if (const FStreamingFilterEntityTreeItem* EntityItem = Item ? Item->CastTo<FStreamingFilterEntityTreeItem>() : nullptr)
		{
			EntityItems.Add(EntityItem);
		}
	}
	if (EntityItems.IsEmpty() || EntityItems.Num() != InTreeItems.Num())
	{
		return nullptr;
	}

	if (MouseEvent.IsLeftAltDown())
	{
		TSharedRef<FStreamingFilterEntityMoveDragDropOp> MoveOperation = MakeShared<FStreamingFilterEntityMoveDragDropOp>();
		for (const FStreamingFilterEntityTreeItem* EntityItem : EntityItems)
		{
			MoveOperation->Elements.Emplace(EntityItem->GetEntity(), EntityItem->GetFilterClass());
		}
		MoveOperation->Construct();
		return MoveOperation;
	}

	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!Compatibility)
	{
		return nullptr;
	}
	FRowHandleArray Rows;
	for (const FStreamingFilterEntityTreeItem* EntityItem : EntityItems)
	{
		const RowHandle Row = Compatibility->FindRowWithCompatibleObject(EntityItem->GetEntity());
		if (Row != InvalidRowHandle)
		{
			Rows.Add(Row);
		}
	}
	return Rows.GetRows().IsEmpty() ? nullptr : Widgets::FTedsDragDropOp::New(MoveTemp(Rows)).ToSharedPtr();
}

#undef LOCTEXT_NAMESPACE
