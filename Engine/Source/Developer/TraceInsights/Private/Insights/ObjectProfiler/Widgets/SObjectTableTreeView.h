// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/Optional.h"

#include <atomic>

// TraceInsights
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"
#include "Insights/ObjectProfiler/IObjectProfilerSession.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingFlat.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectReferencesModel.h"
#include "Insights/ObjectProfiler/ViewModels/SnapshotMetrics.h"
#include "Insights/Table/Widgets/SSessionTableTreeView.h"

namespace UE::Insights
{
	class SSegmentedBarGraph;
}

namespace UE::Insights::Metrics
{
	class SMetricsCollectionView;
}

namespace UE::Insights::ObjectProfiler
{

class IAssetInfoProvider;
class FObjectGroupingByClassCategory;
class FObjectNode;
class FObjectTable;
class SObjectDetailsView;

////////////////////////////////////////////////////////////////////////////////////////////////////

class FObjectSnapshotInfo
{
	friend class SObjectTableTreeView;

public:
	FObjectSnapshotInfo() {}

	uint32 GetId() const { return Id; }

	/** Display text, set by UpdateText(); these are polled every frame by the snapshot selector. */
	const FText& GetName() const { return Name; }
	const FText& GetToolTip() const { return ToolTip; }

private:
	/** Rebuilds Name and ToolTip from the current field values and the view's bUseTracedTotals. Call after either changes. */
	void UpdateText(bool bUseTracedTotals);

private:
	uint32 Id = uint32(-1);
	double StartTime = 0.0;
	double EndTime = 0.0;
	uint32 ObjectCount = 0;
	bool bHasTracedTotals = false;
	FText Name;
	FText ToolTip;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
/**
 * A custom widget used to display the list of objects from a UObject Snapshot.
 */
class SObjectTableTreeView : public SSessionTableTreeView, public IObjectProfilerSession
{
public:
	/** Default constructor. */
	SObjectTableTreeView();

	/** Virtual destructor. */
	virtual ~SObjectTableTreeView();

	SLATE_BEGIN_ARGS(SObjectTableTreeView) {}
	SLATE_END_ARGS()

	/**
	 * Construct this widget
	 * @param InArgs - The declaration data for this widget
	 */
	void Construct(const FArguments& InArgs);

	virtual void ConstructHeaderArea(TSharedRef<SVerticalBox> InHostBox) override;
	virtual TSharedPtr<SWidget> ConstructFooter() override;

	virtual void Reset() override;

	TWeakPtr<SSegmentedBarGraph> GetSegmentedBarGraph() const
	{
		return WeakSegmentedBarGraph;
	}

	void SetSegmentedBarGraph(TWeakPtr<SSegmentedBarGraph> InSegmentedBarGraph)
	{
		WeakSegmentedBarGraph = InSegmentedBarGraph;
	}

	TWeakPtr<SObjectDetailsView> GetObjectDetailsView() const
	{
		return WeakObjectDetailsView;
	}

	void SetObjectDetailsView(TWeakPtr<SObjectDetailsView> InObjectDetailsView);

	void SetSnapshotMetricsView(TWeakPtr<Metrics::SMetricsCollectionView> InSnapshotMetricsView);

	/**
	 * Ticks this widget.  Override in derived classes, but always call the parent implementation.
	 *
	 * @param  AllottedGeometry The space allotted for this widget
	 * @param  InCurrentTime  Current absolute real time
	 * @param  InDeltaTime  Real time passed since last tick
	 */
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/**
	 * Rebuilds the tree (if necessary).
	 * @param bResync - If true, it forces a resync
	 */
	virtual void RebuildTree(bool bResync) override;

	TSharedPtr<IAssetInfoProvider> GetAssetInfoProvider() const
	{
		return WeakAssetInfoProvider.Pin();
	}

	void SetAssetInfoProvider(TSharedPtr<IAssetInfoProvider> InAssetInfoProvider)
	{
		WeakAssetInfoProvider = InAssetInfoProvider.ToWeakPtr();
	}

	TSharedPtr<FObjectNode> GetObjectNode(uint32 ObjectId);
	void SelectObjectNode(uint32 ObjectId);

	/** The current snapshot's runtime references, or null when it has none. Game thread only. */
	TSharedPtr<const FObjectReferencesModel> GetReferencesModel() const { return ReferencesModel; }
	/** Whether names of objects outside the project are masked (UEFN); the runtime references views mask what the table masks. */
	bool IsIdentityMaskingEnabled() const;
	/** The liveness's name for the table, the Metrics panel and the runtime references tab, from the asset info provider. */
	FText GetLivenessDisplayName(TraceServices::EObjectLiveness Liveness) const;
	FText GetLivenessDescription(TraceServices::EObjectLiveness Liveness) const;
	/** How to take a snapshot with runtime references, from the asset info provider. */
	FText GetHowToCaptureReferencesText() const;

	/** The node shown in the tree for the object, which differs from GetObjectNode in the Outer view; null when the filters hide it. */
	TSharedPtr<FTableTreeNode> FindVisibleObjectNode(uint32 ObjectId) const;
	/** Expands the object's ancestors, selects it and scrolls to it. False when the filters hide it or the tree is updating. */
	bool RevealObjectNode(uint32 ObjectId);
	/** RevealObjectNode for the What-if tab, whose result stays though the selection changes. */
	bool RevealObjectNodeForWhatIf(uint32 ObjectId);
	bool IsRevealingForWhatIf() const { return bIsRevealingForWhatIf; }
	bool IsTreeUpdating() const { return bIsUpdateRunning; }

	/** Computes, off the game thread, what removing the objects would free; an empty selection clears the result. */
	void RequestWhatIf(TArray<uint32> ObjectIds);
	/** The last what-if applied, possibly for an earlier request or selection; null after a reset. */
	const FObjectWhatIf* GetWhatIf() const { return WhatIfRunner->GetResult(); }
	bool IsWhatIfComputing() const { return WhatIfRunner->IsComputing(); }
	/** Asks for the selection's what-if and switches the details panel to the What-if tab. */
	void ShowWhatIfForSelection();

	// IObjectProfilerSession
	virtual bool IsHideObjectsExternalToProject() const override { return bHideObjectsExternalToProject; }
	virtual void SetHideObjectsExternalToProject(bool bHide) override;
	virtual FText GetHideObjectsExternalToProjectToolTip() const override;
	virtual bool IsShowOnlyPersistentLevelObjects() const override { return bShowOnlyPersistentLevelObjects; }
	virtual void SetShowOnlyPersistentLevelObjects(bool bShowOnly) override;
	virtual bool IsShowOnlySceneGraphObjects() const override { return bShowOnlySceneGraphObjects; }
	virtual void SetShowOnlySceneGraphObjects(bool bShowOnly) override;
	virtual void SetExternalOperationStatusProvider(TSharedPtr<IAsyncOperationStatusProvider> InStatusProvider) override;
	// End IObjectProfilerSession

	////////////////////////////////////////////////////////////////////////////////////////////////////
	// IAsyncOperationStatusProvider implementation

	virtual bool IsRunning() const override;

	virtual double GetAllOperationsDuration() override;
	virtual double GetCurrentOperationDuration() override;
	virtual uint32 GetOperationCount() const override;
	virtual FText GetCurrentOperationName() const override;
	virtual TOptional<float> GetCurrentOperationProgress() const override;

	////////////////////////////////////////////////////////////////////////////////////////////////////

	bool HasTotalEstimatedMemory() const { return bHasTotalEstimatedMemory; }

	/** The snapshot shown in the table; the class category grouping tags the bar it builds with it so a stale publish can be dropped. */
	uint32 GetCurrentSnapshotId() const { return CurrentSnapshotId; }

	/** False while the table has no rows to show, so the bar hides instead of keeping segments the grouping never rebuilt. */
	bool HasRowsToShow() const { return bHasRowsToShow.load(std::memory_order_relaxed); }

	/** The class category filter set from the Estimated Memory Breakdown bar; it lives on the class category grouping. */
	TArray<FString> GetCategoryFilter() const;

	/** Shows only the class category groups with these display names (an empty array shows all). */
	void SetCategoryFilter(TArray<FString> InCategoryFilter);

	/** True when the current groupings include the one that builds the Estimated Memory Breakdown bar. */
	bool CanFilterByCategory() const;

	void PostApplyAssetsViewPreset();
	/** Shows the runtime reference columns when the snapshot has references and the user wants them, else hides them. */
	void ApplyRuntimeReferenceColumnsVisibility();

protected:
	virtual void InternalCreateGroupings() override;

	virtual void ExtendMenu(TSharedRef<FExtender> Extender) override;
	void ExtendMenuBeforeMisc(FMenuBuilder& MenuBuilder);
	void ExtendMenuAfterMisc(FMenuBuilder& MenuBuilder);

	virtual bool HasCustomNodeFilter() const override;
	virtual bool FilterNodeCustom(const FTableTreeNode& InNode) const override;

	virtual void TreeView_OnMouseButtonDoubleClick(FTableTreeNodePtr NodePtr) override;
	virtual void TreeView_OnSelectionChanged(FTableTreeNodePtr SelectedItem, ESelectInfo::Type SelectInfo) override;

	virtual void OnPreAsyncUpdate() override;

	virtual void UpdateBannerText() override;

private:
	void UpdatePersistentLevelObjects(TArray<TSharedPtr<FObjectNode>>& Nodes);
	void UpdateSceneGraphObjects(TArray<TSharedPtr<FObjectNode>>& Nodes);

	void UpdateAvailableSnapshots();
	void UpdateSnapshotMetricsView();
	/** UpdateSnapshotMetricsView after a filter change, where the view's metrics depend on it. */
	void UpdateFilterDependentMetrics();
	void ConstructSnapshotSelector(TSharedPtr<SHorizontalBox> Box);
	void Snapshot_OnSelectionChanged(TSharedPtr<FObjectSnapshotInfo> InSnapshot, ESelectInfo::Type SelectInfo);
	TSharedRef<SWidget> Snapshot_OnGenerateWidget(TSharedRef<FObjectSnapshotInfo> InSnapshot);
	FText Snapshot_GetSelectedText() const;
	FText Snapshot_GetSelectedToolTipText() const;

	TSharedRef<SWidget> MakeFiltersMenu();

	void ApplyShowOnlyFilterTransition(bool bFilterTurnedOn, bool bWasAnyShowOnlyOn);
	bool IsAssetsViewPresetSelected() const;
	bool IsHideSubObjectsWantedByViewPreset() const;

	/**
	 * Whether Hide External keeps the assets the project's actors use, in their own group: package ownership is on, the snapshot
	 * has objects from the project, and the view can match objects to actors (in the editor).
	 */
	bool DoesHideExternalKeepUsedContent() const;

	/** DoesHideExternalKeepUsedContent() and IsHideExternalApplied(): the used-content group exists. Read on task threads, like the filter flags. */
	bool IsUsedContentGroupEnabled() const;

	/** Whether the used-content group was left expanded in the current snapshot. Read on task threads. */
	bool IsUsedContentGroupExpanded() const { return bIsUsedContentGroupExpanded.load(std::memory_order_relaxed); }

	/** The used-content group's name and tooltip, from the asset info provider. Read on task threads. */
	FUsedContentGroupText GetUsedContentGroupText() const { return UsedContentGroupText; }

	bool IsObjectDetailsViewVisible() const;
	void ToggleObjectDetailsViewVisibility();

	void UpdateSelectionStatsText();
	FText GetNumSelectedObjectsText() const { return NumSelectedObjectsText; }
	FText GetSelectedObjectsText() const { return  SelectedObjectsText; }
	FText GetSelectionStructSizeText() const { return SelectionStructSizeText; }
	FText GetSelectionSystemMemSizeText() const { return SelectionSystemMemSizeText; }
	FText GetSelectionVideoMemSizeText() const { return SelectionVideoMemSizeText; }

	void InitAvailableViewPresets() override;

	TSharedPtr<IAsyncOperationStatusProvider> GetRunningExternalStatusProvider() const;

	/** Shows only the objects of one liveness, whatever the other filters say, over the whole snapshot. None shows all. */
	void SetLivenessFilter(TraceServices::EObjectLiveness InLivenessFilter);
	void BuildRuntimeReferencesFilterMenu(FMenuBuilder& MenuBuilder);
	/** The view summary's parts that don't need package ownership: the permanent pool and the liveness totals. */
	void UpdateViewSummaryLiveness(const TraceServices::IObjectSnapshot& Snapshot);
	bool IsFooterVisible() const;
	bool IsHideExternalApplied() const;

private:
	TSharedPtr<SComboBox<TSharedRef<FObjectSnapshotInfo>>> SnapshotComboBox;
	TArray<TSharedRef<FObjectSnapshotInfo>> AvailableSnapshots;
	TSharedPtr<FObjectSnapshotInfo> SelectedSnapshot;
	static constexpr uint32 InvalidSnapshotId = uint32(-1);
	uint32 CurrentSnapshotId = InvalidSnapshotId;

	TWeakPtr<IAssetInfoProvider> WeakAssetInfoProvider;

	TArray<TSharedPtr<FObjectNode>> ObjectNodes;
	TArray<TSharedPtr<FObjectNode>> Classes;
	TArray<TSharedPtr<FObjectNode>> Packages;

	TSharedPtr<FObjectReferencesModel> ReferencesModel;
	TSharedPtr<FObjectWhatIfRunner> WhatIfRunner;
	bool bIsRevealingForWhatIf = false;
	double ReferencesWaitSeconds = 0.0;
	FSnapshotViewSummary ViewSummary;

	//////////////////////////////////////////////////
	// Filters

	bool bHideObjectsWithZeroReferencingActors = false; // hide objects that are not referenced by any Actor

	bool bHideObjectsWithZeroEstimatedMemory = false; // hide objects with no Estimated Memory (System + Video)
	bool bHideObjectsWithLowEstimatedMemory = false; // hide objects with Estimated Memory (System + Video) < 1 MiB
	bool bHideObjectsWithLowImpact = false; // hide objects with Impact % < 1%

	bool bHideObjectsWithZeroTotalEstimatedMemory = false; // hide objects with no Total Estimated Memory (System + Video)
	bool bHideObjectsWithLowTotalEstimatedMemory = false; // hide objects with Total Estimated Memory (System + Video) < 1 MiB
	bool bHideObjectsWithLowTotalImpact = false; // hide objects with Total Impact % < 1%

	bool bHidePackages = false; // hide packages
	bool bHideSubObjects = false; // hide sub-objects

	bool bHideObjectsExternalToProject = false; // UEFN: hide objects that don't belong to the user's currently-opened projects (see bUsePackageOwnership), except the ones IsUsedContentGroupEnabled groups; a liveness filter overrides it (IsHideExternalApplied)

	bool bShowOnlyPersistentLevelObjects = false; // shows only the objects whose outer chain reaches the Persistent Level
	bool bShowOnlySceneGraphObjects = false; // shows only the Scene Graph objects
	TraceServices::EObjectLiveness LivenessFilter = TraceServices::EObjectLiveness::None; // shows only the objects of this liveness; read on task threads. SetLivenessFilter waits for no update to run; RebuildTree and Reset reset it while one may still run, whose result is then discarded, as for bUsePackageOwnership
	ObjectOwnership::FSavedShowOnlyFilterFlags SavedShowOnlyFilterFlags; // filters the Show-only toggles turned off, restored when the last one is turned off

	// Set once per resync from Insights.MemorySnapshot.UsePackageOwnership, so the async filtering sees what the tree was built with.
	bool bUsePackageOwnership = false; // ownership came from each object's package mount point (simplified mode, set once that pass has run); otherwise from its matched asset
	int32 NumOwnedObjects = 0;
	FText HideExternalKeepsUsedContentToolTipText; // Hide External's tooltip while DoesHideExternalKeepUsedContent()

	TWeakPtr<IAsyncOperationStatusProvider> ExternalStatusProvider;

	TSharedPtr<FObjectGroupingByClassCategory> ClassCategoryGrouping; // owns the category filter set from the Estimated Memory Breakdown bar

	bool bFilterByClassType = false;
	bool bShowOnlyFieldObjects = false; // shows only the UField objects (including UStruct objects)
	bool bShowOnlyStructObjects = false; // shows only the UStruct objects (including UClass and UFunction objects)
	bool bShowOnlyClassObjects = false; // shows only the UClass objects
	bool bShowOnlyFunctionObjects = false; // shows only the UFunction objects
	bool bShowOnlyPackageObjects = false; // shows only the UPackage objects

	bool bCanShowReferencingActors = false;

	bool bIsSimplifiedMode = false;
	bool bShowAdvancedUI = false;
	bool bIsViewPresetsDropDownVisible = false;
	bool bIsAdvancedFilterConfiguratorVisible = false;
	bool bIsHierarchyBreadcrumbTrailVisible = false;

	bool bHasTotalEstimatedMemory = false;
	bool bUseTracedTotals = false; // Insights.MemorySnapshot.UseTracedTotals, read once per resync; the Total columns and the snapshot labels both follow it
	std::atomic<bool> bHasRowsToShow{ false }; // set at the end of each update on the task thread, read by the window on the game thread
	std::atomic<bool> bIsUsedContentGroupExpanded{ false }; // copied from the group node on the game thread before each update, read by the grouping on the task thread
	FUsedContentGroupText UsedContentGroupText; // the asset info provider's texts and the expanded sub-groups, copied on the game thread before each update, read by the grouping on the task thread
	bool bResetUsedContentGroupState = false; // game thread: set on a snapshot change; before the next update, the group starts collapsed and the owned-row flag clears
	std::atomic<bool> bIsEveryOwnedRowFilteredOut{ false }; // set on the task thread: only the used-content group is left; read by the footer on the game thread

	//////////////////////////////////////////////////

	TWeakPtr<SSegmentedBarGraph> WeakSegmentedBarGraph;
	TWeakPtr<SObjectDetailsView> WeakObjectDetailsView;
	TWeakPtr<Metrics::SMetricsCollectionView> WeakSnapshotMetricsView;

	FText NumSelectedObjectsText;
	FText SelectedObjectsText;
	FText SelectionStructSizeText;
	FText SelectionSystemMemSizeText;
	FText SelectionVideoMemSizeText;

	uint64 NextTimestamp = 0;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler
