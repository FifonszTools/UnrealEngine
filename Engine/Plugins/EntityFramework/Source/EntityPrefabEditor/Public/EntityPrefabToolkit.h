// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <atomic>

#include "AdvancedPreviewScene.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h" // FDelegateHandle
#include "Tools/BaseAssetToolkit.h"
#include "EditorUndoClient.h"
#include "DataStorage/Handles.h"
#include "Columns/VerseAccessSpecifierColumns.h"
#include "DataStorage/Scope/EditorDataScopeTypes.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "EntityPrefabEditorMenuContext.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#define UE_API ENTITYPREFABEDITOR_API

namespace UE::Editor::DataStorage
{
	class FTedsFilter;
	class STedsCompositeHierarchyViewer;

	namespace QueryStack
	{
		class FRowFilterNode;
	}
}

class AEntityProxyActor;
class FSubobjectEditorTreeNode;
class UEntityPrefab;
class SEntityPrefabViewport;
class SSubobjectEditor;
class FAdvancedPreviewScene;
class FSpawnTabArgs;
class FEditorViewportClient;
class UAssetEditor;
class IStructureDetailsView;
class FTabManager;
class FEntityPrefabEditorViewportClient;
class UTypedElementSelectionSet;
class UViewportInteractionsBehaviorSource;
struct FToolMenuContext;

namespace verse
{
	class mesh_component;
	class entity;
	class component;
}

namespace EntityPrefabToolkitLocals
{
	class FPrefabEditorWorldNode;
}

/*
 * Editor to edit a prefab of an entity. Will create a blueprint class and then can be used to add to a level.
 */
class FEntityPrefabToolkit : public FBaseAssetToolkit, public FSelfRegisteringEditorUndoClient, public FTickableEditorObject, public FGCObject
{
public:
	UE_API explicit FEntityPrefabToolkit(UAssetEditor* InOwningAssetEditor, const FName& InWidgetsPurposeNamespace = NAME_None);
	UE_API ~FEntityPrefabToolkit();

	enum class ESelectionType
	{
		Replace, // Selection will always be set to only the given element(s)
		Append,  // Selection will only, regardless of the current selection state of the given element(s)
		Toggle,  // Selection will toggle on / off based on the current state of the given element(s)
	};
	/**
	 * Selects an entity. Passing in nullptr is a way to clear the selection.
	 * @param Entity The entity to select.
	 * @param SelectionType Specification of the selection behavior.
	 */
	UE_API void SelectEntity(const verse::entity* Entity, ESelectionType SelectionType = ESelectionType::Replace);
	/**
	 * Selects the given handles in the prefab editor.
	 * @param EntityHandles The typed element handles to select. Clears selection if empty.
	 * @param SelectionType Specification of the selection behavior.
	 */
	UE_API void SelectEntities(TArrayView<FTypedElementHandle> EntityHandles, ESelectionType SelectionType = ESelectionType::Replace);

	/**
	 * Convenience method to query  because it handles caching the result. It can also be used if TEDS is not enabled.
	 */
	UE_API TArray<TWeakObjectPtr<verse::entity>> QuerySelectedEntities() const;


	/**
	 * Get all components marked as selected in TEDS
	 */
	UE_API TArray<TWeakObjectPtr<verse::component>> QuerySelectedComponents() const;

#if WITH_AUTOMATION_WORKER
	/**
	 * Returns all verse::component objects currently visible in the subobject editor for the selected entity.
	 * The result reflects the live state of the editor tree — components appear here only after the toolkit
	 * has ticked and called UpdateTree() in response to the TEDS component-row registration.
	 */
	UE_API TArray<TWeakObjectPtr<verse::component>> QueryComponentsOnSelectedEntity() const;
#endif

	/** Row handle of each removed-component ghost row currently selected in the prefab outliner. */
	TArray<UE::Editor::DataStorage::RowHandle> QuerySelectedRemovedComponents() const;

	/** Row handle of each removed-entity ghost row currently selected in the prefab outliner. */
	TArray<UE::Editor::DataStorage::RowHandle> QuerySelectedRemovedEntities() const;

	UE::Editor::DataStorage::ICoreProvider* GetDataStorage() const { return DataStorage; }

	/**
	 * Returns the UEntityPrefab asset for each selected entity that is a prefab. Deduplicates if multiple selections map to the same asset
	 * Plain entities and components are ignored.
	 */
	TArray<UEntityPrefab*> QuerySelectedPrefabAssets() const;

	/**
	 * Includes a filled UEntityPrefabEditorMenuContext.
	 * @param ClickInfo The viewport click that opened the menu, or null when it was opened from the outliner.
	 */
	[[nodiscard]] FToolMenuContext MakeContextMenuContext(TSharedPtr<UEntityPrefabEditorMenuContext::FViewportClickInformation> ClickInfo);

	/** 
	 * Selects the children of the currently selected entity, components are ignored. When bAppendSelection 
	 * is false, the current selection will be cleared and replaced with the descendant selection
	 */
	void SelectDescendants(bool bImmediateChildrenOnly, bool bAppendSelection = true, bool bSelectComponents = false);

	// These are public so that the context menu and viewport can trigger them
	// If no client provided, use the actual focused client
	// TODO: These, and the other command callbacks, might be best placed in some other file.
	UE_API void FocusOnClickedPoint(FEditorViewportClient* TargetedClient, const FVector3d& Location);
	UE_API void FocusOnSelection();
	UE_API void FocusOnSelection(FEditorViewportClient* TargetedClient);
	void ExpandWithParentsInOutliner(verse::entity* Entity);

	/** FBaseAssetToolkit overrides */
	UE_API virtual AssetEditorViewportFactoryFunction GetViewportDelegate() override;
	UE_API virtual TSharedPtr<FEditorViewportClient> CreateEditorViewportClient() const override;
	UE_API virtual TSharedPtr<class FEditorViewportTabContent> CreateEditorViewportTabContent() const override;
	UE_API virtual FText GetTabSuffix() const override;
	UE_API virtual FText GetToolkitName() const override;
	UE_API virtual FText GetToolkitToolTipText() const override;
	UE_API virtual FName GetToolkitFName() const override;
	/** Forces read-only (View) mode for a cooked prefab package or a bare generated class, regardless of the requested open method */
	UE_API virtual EAssetOpenMethod GetOpenMethod() const override;


	UE_API void OnComponentsEdited();

	/** FEditorUndoClient Interface */
	UE_API virtual void PostUndo(bool bSuccess) override;
	UE_API virtual void PostRedo(bool bSuccess) override;

	/* Get the name of the selection set entities in this prefab editor belong too */
	FName GetTEDSSelectionSetName() const
	{
		return SelectionSetName;
	}

	/** @return true if InEntity is the root entity of the prefab being edited */
	UE_API bool IsRootEntity(verse::entity* InEntity) const;

	/** @returns The root entity of the prefab being edited. */
	verse::entity* GetRootEntity() const { return RootEntity.Get(); }

	/**
	 * @returns The generated class of the prefab being edited. Works whether the editing object is a live
	 * UEntityPrefab (normal editing) or a bare UBlueprintGeneratedClass (a cooked prefab opened read-only)
	 */
	UClass* GetPrefabGeneratedClass() const;

	UE_API UWorld* GetWorld() const;

	/**
	 * Runs Action for the TEDS UI widget row of every viewport pane of this editor. The viewport widget in the prefab editor
	 * is interacted with through capability columns on the widget row.
	 * Return true from the delgate to continue exectution, false to stop.
	 */
	void ForEachViewportWidgetRow(TFunctionRef<bool(UE::Editor::DataStorage::ICoreProvider&, UE::Editor::DataStorage::RowHandle)> Action) const;

	/**
	 * False whenever the toolkit isn't open for Edit: a cooked/generated-class prefab always reports false, and an uncooked prefab may 
	 * report false too if it was explicitly opened for View
	 */
	bool IsEditingEnabled() const { return GetOpenMethod() == EAssetOpenMethod::Edit; }

protected:

	// Since our viewport is not set to be realtime, we have to invalidate it whenever we change anything that causes a render to be needed.
	UE_API void InvalidateViewport();

	/** FBaseAssetToolkit overrides */
	UE_API virtual void PostInitAssetEditor() override;
	UE_API virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& TabManager) override;
	UE_API virtual TSharedRef<SDockTab> SpawnTab_Details(const FSpawnTabArgs& Args) override;
	UE_API virtual void SetEditingObject(UObject* InObject) override;
	UE_API virtual void CreateWidgets() override;
	UE_API virtual void CreateEditorModeManager() override;
	UE_API virtual void OnClose() override;
	UE_API virtual void OnBuildViewportInteractions(UViewportInteractionsBehaviorSource* Source) override;
	virtual void AddViewportOverlayWidget(TSharedRef<SWidget> InViewportOverlayWidget, int32 ZOrder /* = INDEX_NONE */) override;
	virtual void RemoveViewportOverlayWidget(TSharedRef<SWidget> InViewportOverlayWidget) override;
	/* Overrides the Ctrl+B action, browsing to any prefabs that are currently selected in the Outliner. By default, browses to the opened asset */
	virtual void FindInContentBrowser_Execute() override;

	/** Creates a required tab for prefab editing */
	UE_API virtual TSharedRef<SDockTab> SpawnTab_Viewport(const FSpawnTabArgs& Args) override;
	UE_API virtual TSharedRef<SDockTab> SpawnTab_Outliner(const FSpawnTabArgs& Args);
	UE_API virtual TSharedRef<SDockTab> SpawnTab_PreviewSceneSettings(const FSpawnTabArgs& Args);
	UE_API virtual TSharedRef<SDockTab> SpawnTab_ClassSettings(const FSpawnTabArgs& Args);

private:
	TSharedRef<SDockTab> SpawnTab_PreviewAccess(const FSpawnTabArgs& Args);

	//~ FTickableEditorObject Begin
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	//~ FTickableEditorObject End

	UObject* GetSubobjectEditorContextObject() const;
	void OnSubobjectEditorSelectionChanged(const TArray<TSharedPtr<FSubobjectEditorTreeNode, ESPMode::ThreadSafe>>& Shareds);

	void CreateAddEntitySubmenu(UToolMenu* InMenu, verse::entity* OwningEntity);

	// TEDS Selection related functionality
	void SetupQueries();
	void ShutdownQueries();
	void ClearSelection();

	void OnEntityProxyActorsToggled();

	// Stores the root row on the prefab's published editing scope stack to keep Verse access scope resolution in sync
	void SetEditingScopeRootRow(UE::Editor::DataStorage::RowHandle NewRootRow);

	bool SelectionContainsRootEntity() const;
	void UpdateGizmoPivotLocation(TConstArrayView<TWeakObjectPtr<verse::entity>> EntitySelection, TConstArrayView<TWeakObjectPtr<verse::component>> ComponentSelection);

	void CreateFilters(TArray<TSharedPtr<UE::Editor::DataStorage::FTedsFilter>>& OutArray);

	// These handle updating the selection via TEv1 if TEDS is not enabled
	void OnEditorModeManagerSelectionChanged(const UTypedElementSelectionSet* InSelectionSet);
	void PreEditorModeManagerSelectionChanged(const UTypedElementSelectionSet* InSelectionSet);

	// Delete is generic over the selection and supports entities and components; components go with their owner when both are selected.
	bool CanDeleteSelection() const;
	void DeleteSelection();
	// TODO: These action callbacks might be better placed in some other class (same goes for their registration)
	// Copy, Cut and Duplicate only support entities, so they are disabled when the selection contains components.
	bool CanCopySelectedEntities() const;
	void CopySelectedEntities();
	bool CanCutSelectedEntities() const;
	void CutSelectedEntities();
	bool CanPasteCopiedEntities();
	void PasteSelectedEntities();

	bool CanRenameSelectedEntities() const;
	void RenameSelectedEntities();

	bool IsComponentSelectionValid() const;

	void CreateHierarchyViewer();
	void OnHierarchyViewerSelectionChanged(UE::Editor::DataStorage::RowHandle SelectedRow, ESelectInfo::Type SelectInfo);
	
	void SelectComponentInSubobjectEditor(const verse::component* Component, bool bSelectUsingCtrlDown);
	void SelectComponentsInSubobjectEditor(TConstArrayView<TWeakObjectPtr<verse::component>> Components);
	
	void GetHierarchyViewerCustomMapping(const FName& HierarchyId, const UE::Editor::DataStorage::RowHandle Row, UE::Editor::DataStorage::FMapKey& OutMapKey) const;

	/** Updates the outliner for the access preview: re-filters its rows, which Preview leaves out, and updates its cells' marks */
	void RefreshOutlinerAccessPreview();

	/** Updates every view that depends on Verse access after it changes: the outliner, the subobject tree, the details panel and the selection */
	void RefreshVerseAccessViews();

	/** Whether Preview hides any selected entity or component */
	bool IsSelectionHiddenByAccessPreview() const;

	FText GetOutlinerStatusBarText() const;
	void OnModelChanged();

	void OnToggleShowFilteredParentHierarchy(bool bInShowParentRowsWhenFiltered) const;
	void OnToggleExpandNewRows(bool bInExpandNewRows) const;

	/**
	 * Puts this editor's context columns on a viewport's widget row and parents that row to the prefab editor's scope.
	 * Called by the viewport layout while a pane is being created, before the viewport widget is constructed.
	 */
	void ConfigureViewportWidgetRow(UE::Editor::DataStorage::RowHandle WidgetRow);

	/**
	 * Puts the columns that describe the prefab's root entity on a viewport's widget row.
	 *
	 * Separate from ConfigureViewportWidgetRow because the root entity does not exist yet when a viewport is created: it
	 * is assigned in PostInitAssetEditor, which then calls this for every viewport row that already exists.
	 */
	void AddRootEntityColumnsToViewportWidgetRow(UE::Editor::DataStorage::RowHandle WidgetRow);

	/**
	 * @return the widget row of the viewport the user is interacting with, or InvalidRowHandle if none is.
	 *
	 * A viewport client only knows its own widget, so the match is made by widget, which means this only ever finds
	 * viewports that are SEditorViewports and so publish FViewportEditorViewportColumn.
	 */
	UE::Editor::DataStorage::RowHandle FindFocusedViewportWidgetRow() const;

	/** @return the widget row of the viewport an overlay widget should go on, or InvalidRowHandle if there is none. */
	UE::Editor::DataStorage::RowHandle FindOverlayTargetViewportRow() const;

public:
	UE_API bool CanDuplicateSelectedEntities() const;
	UE_API void DuplicateSelectedEntities();

	UE_API virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	UE_API virtual FString GetReferencerName() const override;

	/** Additional Tab to select mesh/actor to add a 3D preview in the scene. */
	static UE_API const FName OutlinerTabID;

	/** Additional Tab to configure preview profile settings. */
	static UE_API const FName PreviewSettingsTabID;

	/** Additional Tab to display a small subset of the Verse Class Settings panel. */
	static UE_API const FName ClassSettingsTabID;

	/** The bar a viewport shows while previewing access specifiers */
	TSharedRef<SWidget> MakeAccessPreviewBanner();

	/** Adds Preview Access Specifiers to the Tools menu of every prefab editor. Call once, from within a tool menu owner scope. */
	static void RegisterToolsMenu();

private:
	/** Tab to choose the Verse path content is viewed as. Opened from the Tools menu or the viewport banner. */
	static const FName PreviewAccessTabID;

	/** Scene in which the 3D preview of the asset lives. */
	TSharedPtr<FAdvancedPreviewScene> AdvancedPreviewScene;

	// These might someday be stored somewhere else (perhaps the asset editor?)
	TWeakObjectPtr<verse::entity> RootEntity = nullptr;
	TWeakObjectPtr<AEntityProxyActor> RootProxyActor = nullptr;

	/** TEDS based Hierarchy view of the prefab being edited */
	TSharedPtr<UE::Editor::DataStorage::STedsCompositeHierarchyViewer> HierarchyViewer;

	/** Subobject editor to show components on the entity. */
	TSharedPtr<SSubobjectEditor> SubobjectEditor;

	/** The name of the selection set this instance uses in TEDS */
	FName SelectionSetName;

	bool bNeedsRefresh = true;
	bool bSelectionDirty = true;
	/** Atomic because the type info processor can set these from worker threads. */
	std::atomic<bool> bRebuildFilters = false;
	std::atomic<bool> bVerseAccessNeedsRefresh = false;

	/** FVerseAccessSpecifierEnforcementColumn's scope data version as of the last check */
	UE::Editor::DataStorage::Scope::FScopeDataVersion LastAccessEnforcementVersion;

	/** Whether access specifiers were enforced as of the last Verse access refresh. Unset until the first check. */
	TOptional<bool> LastAccessEnforced;

	/**
	 * Selection is stored in TEDS as the source of truth. To get updated selection, use QuerySelectedEntities()
	 * This cache is only here as a way to push the updated selection state to the scene proxies
	 * in the case that an object was de-selected.
	 * Do not use this for anything else
	 */
	TArray<TWeakObjectPtr<verse::entity>> PreviousFrameSelection;

	/**
	 * Similar to PreviousFrameSelection, this cache is only here as a way to push the updated selection state to the scene proxies
	 * in the case that a component was de-selected. Do not use this for anything else
	 */
	TArray<TWeakObjectPtr<verse::component>> PreviousFrameComponentSelection;

	FDelegateHandle OnActorSpawnedHandle;
	FDelegateHandle OnActorDestroyedHandle;

	TSharedPtr<EntityPrefabToolkitLocals::FPrefabEditorWorldNode> PrefabEditorWorldNode;
	// Filters out rows the prefab editor's editing scope can't show
	TSharedPtr<UE::Editor::DataStorage::QueryStack::FRowFilterNode> VerseAccessNode;

	// Cached counts for the prefab editor, gets recalculated on ModelChanged
	int32 OutlinerTotalItemCount, OutlinerEntityCount, OutlinerPrefabCount;
	uint64 OutlinerVisibleCount, OutlinerSelectedCount;

	TArray<UE::Editor::DataStorage::QueryHandle> QueryHandles;
	UE::Editor::DataStorage::QueryHandle PrefabColumnQueryHandle;
	UE::Editor::DataStorage::QueryHandle AlertColumnsQueryHandle;

	UE::Editor::DataStorage::ICoreProvider* DataStorage;

	/** Context row for the Editor Scope Tree system */
	UE::Editor::DataStorage::RowHandle PrefabEditorScopeRow = UE::Editor::DataStorage::InvalidRowHandle;

	/** The access preview as of the last check */
	FVerseAccessPreviewColumn LastAccessPreview;

	/** Activates the processor that updates the access preview marks on the outliner's cells */
	FName MarkOutlinerForAccessPreviewActivationName;

	/** Editor Scope Tree row that anchors the Details panel below the prefab editor scope.
	 *  Pushed in SpawnTab_Details so property visibility checks see the correct editing scope. */
	UE::Editor::DataStorage::RowHandle DetailsPanelScopeRow = UE::Editor::DataStorage::InvalidRowHandle;

	bool bComponentSelectionValid = true;
};

#undef UE_API
