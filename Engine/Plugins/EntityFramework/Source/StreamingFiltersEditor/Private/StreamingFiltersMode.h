// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/IDelegateInstance.h"
#include "ISceneOutlinerMode.h"
#include "SceneOutlinerFwd.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FDragDropOperation;
class SSceneOutliner;
class SStreamingFiltersBrowser;
class SWidget;
class UClass;
class UTypedElementSelectionSet;
class UWorld;
namespace verse { class entity; }

/**
 * Scene outliner mode of the Streaming Filters editor, modeled on the actor Data Layers Outliner (FDataLayerMode):
 * filter rows with their entities as children, the same gear menu and context menu, keeping only the actions that
 * mean the same thing for streaming filters. Every edit goes through UStreamingFiltersEditorSubsystem.
 */
class FStreamingFiltersMode : public ISceneOutlinerMode
{
public:
	enum class EItemSortOrder : int32
	{
		Filter = 10,
		Member = 15,
		Entity = 20,
	};

	/** InBrowser receives the selected filters for its details panel; it can be null (pickers, tests). */
	FStreamingFiltersMode(SSceneOutliner* InSceneOutliner, SStreamingFiltersBrowser* InBrowser);
	virtual ~FStreamingFiltersMode();

	virtual void Rebuild() override;
	virtual TSharedPtr<SWidget> CreateContextMenu() override;
	virtual void InitializeViewMenuExtender(TSharedPtr<FExtender> Extender) override;
	virtual int32 GetTypeSortPriority(const ISceneOutlinerTreeItem& Item) const override;
	virtual ESelectionMode::Type GetSelectionMode() const override
	{
		return ESelectionMode::Multi;
	}
	virtual bool SupportsKeyboardFocus() const override
	{
		return true;
	}
	virtual bool IsInteractive() const override
	{
		return true;
	}
	virtual bool CanRename() const override
	{
		return false;
	}
	virtual bool CanRenameItem(const ISceneOutlinerTreeItem& Item) const override
	{
		return false;
	}
	virtual bool CanCustomizeToolbar() const override
	{
		return true;
	}
	virtual bool ShowStatusBar() const override
	{
		return true;
	}
	virtual bool ShowViewButton() const override
	{
		return true;
	}
	virtual bool ShowFilterOptions() const override
	{
		return true;
	}
	virtual FText GetStatusText() const override;
	virtual FSlateColor GetStatusTextColor() const override;

	virtual void OnItemDoubleClick(FSceneOutlinerTreeItemPtr Item) override;
	virtual FReply OnKeyDown(const FKeyEvent& InKeyEvent) override;
	virtual void OnItemPassesFilters(const ISceneOutlinerTreeItem& Item) override;
	virtual void OnItemSelectionChanged(FSceneOutlinerTreeItemPtr TreeItem, ESelectInfo::Type SelectionType, const FSceneOutlinerItemSelection& Selection) override;

	virtual bool CanSupportDragAndDrop() const override
	{
		return true;
	}
	virtual bool ParseDragDrop(FSceneOutlinerDragDropPayload& OutPayload, const FDragDropOperation& Operation) const override;
	virtual FSceneOutlinerDragValidationInfo ValidateDrop(const ISceneOutlinerTreeItem& DropTarget, const FSceneOutlinerDragDropPayload& Payload) const override;
	virtual void OnDrop(ISceneOutlinerTreeItem& DropTarget, const FSceneOutlinerDragDropPayload& Payload, const FSceneOutlinerDragValidationInfo& ValidationInfo) const override;
	virtual TSharedPtr<FDragDropOperation> CreateDragDropOperation(const FPointerEvent& MouseEvent, const TArray<FSceneOutlinerTreeItemPtr>& InTreeItems) const override;

	/** Removes the entities of the given entity rows from the filter of their row. The outliner's delete action. */
	void DeleteItems(const TArray<TWeakPtr<ISceneOutlinerTreeItem>>& Items);

	/** The filter classes of the selected filter rows. */
	TArray<UClass*> GetSelectedFilterClasses() const;

	/** The entities of the selected entity rows. */
	TArray<verse::entity*> GetSelectedEntityRowEntities() const;

	/** Whether entity rows are shown (the inverse of the gear menu's "Hide Entities"). */
	bool AreEntitiesShown() const
	{
		return !bHideEntities;
	}

	/** Names of the context menus, for extension and tests. */
	static const FName ContextMenuBaseName;
	static const FName ContextMenuName;

protected:
	virtual TUniquePtr<ISceneOutlinerHierarchy> CreateHierarchy() override;

private:
	static void RegisterContextMenu();

	void OnLevelSelectionChanged(const UTypedElementSelectionSet* SelectionSet);
	void OnPostLoadMapWithWorld(UWorld* World);
	void OnPlaySessionChanged(bool bIsSimulating);
	TArray<verse::entity*> GetEntitiesFromOperation(const FDragDropOperation& Operation) const;

	/** Gear menu toggles, saved per user like the actor outliner's. */
	bool bHideEntities = false;
	bool bShowOnlySelected = false;
	bool bHighlightSelected = false;

	SStreamingFiltersBrowser* Browser = nullptr;

	/** Number of filter rows that passed the filters, for the status bar. */
	int32 FilteredFilterCount = 0;

	FDelegateHandle SelectionChangedHandle;
	TWeakObjectPtr<UTypedElementSelectionSet> WatchedSelectionSet;
};
