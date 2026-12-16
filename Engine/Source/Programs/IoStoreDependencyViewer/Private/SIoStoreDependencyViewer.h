// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "IoStoreConfigHelpers.h"
#include "IoStoreLoader.h"
#include "ViewerPresentation.h"
#include "PolledTaskSlot.h"
#include "Tasks/Task.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"
#include "Widgets/Views/SListView.h"
#include "IO/IoContainerId.h"
#include "IO/IoChunkId.h"

#include <atomic>

class ITableRow;
class SMultiLineEditableText;
class STableViewBase;
class STextBlock;
class SSearchBox;
class SCheckBox;
class SDependencyGraphPanel;
class SSearchSummaryPanel;
class FContainerLoadingProgress;
template <typename OptionType> class SComboBox;

/**
 * IoStore Dependency Viewer Widget
 * Loads and displays IoStore container files (.utoc, .uondemandtoc).
 * Thin Slate consumer of FIoStoreLoader — widget owns UI state, loader owns data + loading ops.
 */
class SIoStoreDependencyViewer : public SCompoundWidget
{
	friend class FIoStoreScriptRunner;

public:
	SLATE_BEGIN_ARGS(SIoStoreDependencyViewer) {}
		SLATE_ARGUMENT(FString, InitialPath)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SIoStoreDependencyViewer();

	/** Load IoStore containers from a local directory (async). Shows progress dialog. */
	bool LoadFromDirectory(const FString& DirectoryPath);

	/** Access to the underlying loader */
	TSharedPtr<FIoStoreLoader> GetLoader() const { return Loader; }

	// ========================================================================
	// Async API driven by script runner / user button clicks
	// ========================================================================

	/** Start loading a cloud build. Returns true if started, false if another op is in progress. */
	bool BeginLoadCloudBuild(const IoStoreConfig::FCloudBuildConfig& Config);

	/** Start loading from a directory. */
	bool BeginLoadFromDirectory(const FString& DirectoryPath);

	/** Start exporting all assets to JSON. */
	bool BeginExportAssetsToJson(const FString& OutputPath);

	/** Start exporting deps to JSON. */
	bool BeginExportDepsToJson(const FString& OutputPath, const FString& RootPackage = FString(), int32 Depth = -1);

	/** Set search filter text (for script-based asset selection) */
	void SelectAsset(const FString& AssetName);

	/**
	 * Script-driven equivalents of the two toolbar combos and the selection, so the UI decisions
	 * can be driven headlessly. Each routes through the same handler the combo does, rather than
	 * setting state directly -- a script that bypassed the handler would not exercise the thing
	 * a test is there to cover.
	 *
	 * @return false if the name is not one of the combo's values.
	 */
	bool SetGraphViewModeByName(const FString& ModeName);
	bool SetContainerVariantByName(const FString& VariantName);

	/** Deselect, so the no-selection branches of the refresh decision can be scripted. */
	void ClearAssetSelection();

	/**
	 * Write the current view state as JSON: view mode, container-variant preference, selected
	 * asset, graph node count, filtered asset count. This is what makes a scripted UI run
	 * assertable -- an export of the loader's data would not reflect what the UI rebuilt.
	 *
	 * @return false if the file could not be written.
	 */
	bool ExportViewStateToJson(const FString& OutputPath) const;

	/** Graph depth / referencer depth spinners. Clamped to >= 0; depth 0 means the root only. */
	void SetGraphDepth(int32 NewDepth);
	void SetReferencerDepth(int32 NewDepth);

	/** The "Match tags" checkbox next to the search box. */
	void SetMatchTags(bool bEnabled);

	/** The asset list's search box, which drives FilteredAssets and the All Assets highlight. */
	void SetAssetSearch(const FString& Text);

	/** The graph's regex filter box. */
	void SetGraphSearch(const FString& Pattern);

	/** The Zoom-to-Fit button. */
	void ZoomGraphToFit();

	/**
	 * Capture the viewer window to a PNG. Uses FSlateApplication so the capture is of what the
	 * app actually rendered, independent of which window happens to be in front.
	 *
	 * @return false if Slate is unavailable, the widget has no window, or the file write failed.
	 */
	bool CaptureScreenshot(const FString& OutputPath);

	/** Block until any in-flight background task completes. Call before destroying the widget. */
	void WaitForBackgroundTask();

	/** Check if an async operation (loading or exporting) is in progress. */
	bool IsOperationInProgress() const;

	/**
	 * Whether the last finished container export wrote its file.
	 *
	 * @return unset if none has finished since the last call; the script runner consumes it so a
	 *         failed export cannot leave a later step's exit code at 0.
	 */
	TOptional<bool> ConsumeLastContainerExportResult();

	/** Clears all data and UI state */
	void ClearAllData();

	/**
	 * Automation mode: auto-close the progress dialog after loading completes.
	 * Set true when driving the widget from FIoStoreScriptRunner.
	 */
	void SetAutoCloseProgressDialogs(bool bAutoClose) { bAutoCloseProgressDialogs = bAutoClose; }
	bool GetAutoCloseProgressDialogs() const { return bAutoCloseProgressDialogs; }

	/**
	 * IoStoreViewer::GetDisplayFileName against this widget's loader. The name resolution lives
	 * in ViewerPresentation.h, which is where its tests can reach it; this widget only supplies
	 * the graph.
	 *
	 * A .uondemandtoc container has no directory index, so its chunks only ever get the
	 * "Chunk_<hex>" placeholder; the real name lives on the .utoc twin, which shares the
	 * PackageId.
	 */
	FString ResolveDisplayName(const TSharedPtr<FIoStoreAssetInfo>& AssetInfo) const;

private:
	/**
	 * Does this asset match the current search box text? Lifted out of UpdateAssetList so the
	 * body it runs in -- a visitor called under the graph's lock -- stays short.
	 *
	 * @param bSearchTextIsHex whether the query can match a hex stringification at all; decided
	 *        once per sweep because computing it per asset would allocate.
	 */
	bool MatchesSearchText(const TSharedPtr<FIoStoreAssetInfo>& Asset, bool bSearchTextIsHex) const;

	// Menu actions
	FReply OnLoadDirectoryClicked();
	FReply OnRefreshClicked();
	FReply OnClearClicked();
	FReply OnCloudDownloadClicked();
	FReply OnLoadCloudBuildClicked();

	// Asset list callbacks
	TSharedRef<ITableRow> OnGenerateRowForAssetList(TSharedPtr<FIoStoreAssetInfo> AssetInfo, const TSharedRef<STableViewBase>& OwnerTable);
	void OnAssetListSelectionChanged(TSharedPtr<FIoStoreAssetInfo> AssetInfo, ESelectInfo::Type SelectInfo);

	// Dependency list callbacks
	TSharedRef<ITableRow> OnGenerateRowForDependencyList(TSharedPtr<FAssetDependency> Dependency, const TSharedRef<STableViewBase>& OwnerTable);
	void OnDependencyListSelectionChanged(TSharedPtr<FAssetDependency> Dependency, ESelectInfo::Type SelectInfo);

	// Search
	void OnSearchTextChanged(const FText& InText);
	void OnSearchModeChanged(int32 NewMode);

	// Graph controls
	void OnDepthChanged(int32 NewDepth);
	int32 GetCurrentDepth() const { return CurrentTreeDepth; }
	void OnReferencerDepthChanged(int32 NewDepth);
	int32 GetCurrentReferencerDepth() const { return CurrentReferencerDepth; }
	FReply OnZoomToFitClicked();

	/** Centre the graph on the selected asset; disabled when nothing is selected. */
	FReply OnFocusSelectedClicked();
	bool IsFocusSelectedEnabled() const;

public:
	/** Open or close a collapsed dependency cycle in the container view. @return false if absent. */
	bool ToggleContainerCluster(const FString& Label);

	/**
	 * Choose how the container view arranges itself.
	 * @return false for a name that is not a layout, so a script says so rather than silently
	 *         leaving the view as it was.
	 */
	bool SetContainerLayoutByName(const FString& LayoutName);

private:
	TArray<TSharedPtr<FString>> ContainerLayoutOptions;
	TSharedRef<SWidget> OnGenerateContainerLayoutWidget(TSharedPtr<FString> InOption);
	void OnContainerLayoutChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo);
	/** Layout controls: shown wherever the shared layout code runs. */
	EVisibility GetContainerControlsVisibility() const;

	/** Partial-load banner: shown while PartialLoadBannerText is set. */
	EVisibility GetPartialLoadBannerVisibility() const;
	FText GetPartialLoadBannerText() const;

	/** Controls that only the container graph can act on. */
	EVisibility GetContainerOnlyControlsVisibility() const;

	/** Controls that only bound the per-asset walk. */
	EVisibility GetDepthControlsVisibility() const;

public:
	FText GetCurrentContainerLayoutText() const;

	/** How tightly coupled two containers must be for the clustered layout to ring them together. */
	void SetClusterThreshold(int32 InThreshold);
	int32 GetClusterThreshold() const;
	void OnClusterThresholdCommitted(int32 InThreshold, ETextCommit::Type CommitType);
	void SetClusterThresholdFromSlider(int32 InThreshold);

	/** How many of the heaviest pak edges the container view draws; 0 for all. */
	void SetMaxContainerEdges(int32 InMax);
	void OnMaxContainerEdgesCommitted(int32 InMax, ETextCommit::Type CommitType);
	void SetMaxContainerEdgesFromSlider(int32 InMax);
	int32 GetMaxContainerEdges() const;

private:
	void OnGraphViewModeChanged(TSharedPtr<FString> NewMode, ESelectInfo::Type SelectInfo);
	TSharedRef<SWidget> OnGenerateGraphViewModeWidget(TSharedPtr<FString> InItem);
	FText GetCurrentGraphViewModeText() const;

	void OnContainerVariantChanged(TSharedPtr<FString> NewVariant, ESelectInfo::Type SelectInfo);
	TSharedRef<SWidget> OnGenerateContainerVariantWidget(TSharedPtr<FString> InItem);
	FText GetCurrentContainerVariantText() const;

	void OnGraphSearchTextChanged(const FText& InText);

	// UI update functions
	void UpdateAssetList();
	void UpdateAssetInfoPanel(TSharedPtr<FIoStoreAssetInfo> AssetInfo);
	void BuildDependencyGraph(TSharedPtr<FIoStoreAssetInfo> RootAsset);

	/** Build the whole-build graph. Separate because a layout change rebuilds it without a selection. */
	void BuildDependencyGraphForAllAssets();

	// Navigation
	FReply OnNavigateBackClicked();
	FReply OnNavigateForwardClicked();
	bool CanNavigateBack() const;
	bool CanNavigateForward() const;
	void NavigateToAsset(TSharedPtr<FIoStoreAssetInfo> Asset, bool bAddToHistory);

	// File menu
	void MakeFileMenu(FMenuBuilder& MenuBuilder);
	void OnExportAssetsJsonClicked();
	void OnExportDepsJsonClicked();
	void OnExportDepsSubgraphJsonClicked();

	// Async operation management
	void PollAsyncOperation();        // Called by active timer on main thread
	void FinalizeAsyncLoad();         // Called on main thread when background loading completes
	void FinalizeAsyncExport();       // Called on main thread when background export completes

	// Context menu handlers
	TSharedPtr<SWidget> OnReferencersContextMenuOpening();
	TSharedPtr<SWidget> OnHardDepsContextMenuOpening();
	TSharedPtr<SWidget> OnSoftDepsContextMenuOpening();
	void CopyReferencersToClipboard();
	void CopyHardDepsToClipboard();
	void CopySoftDepsToClipboard();

	/** Register the active timer that polls Loader->PollProgress() from the main thread. */
	void StartProgressPolling();

	// UI state
	TSharedPtr<SListView<TSharedPtr<FIoStoreAssetInfo>>> AssetListView;
	TSharedPtr<SSearchSummaryPanel> SearchSummaryPanel;
	TSharedPtr<SListView<TSharedPtr<FAssetDependency>>> HardDependenciesListView;
	TSharedPtr<SListView<TSharedPtr<FAssetDependency>>> SoftDependenciesListView;
	TSharedPtr<SListView<TSharedPtr<FAssetDependency>>> ReferencersListView;
	TSharedPtr<STextBlock> StatusText;

	/**
	 * IoStoreViewer::DescribePartialLoad of the last finished load; empty hides the banner.
	 * Widget-owned and set on the game thread when a load finalizes, so painting the banner
	 * never reads the loader's stats.
	 */
	FString PartialLoadBannerText;
	TSharedPtr<SMultiLineEditableText> AssetInfoText;
	TSharedPtr<SDependencyGraphPanel> GraphPanel;
	TSharedPtr<SSearchBox> SearchBox;
	/** The graph's regex filter box. Held so SetGraphSearch can show the pattern it applied --
	 * a screenshot with an active filter and an empty box misreports what the tool is doing. */
	TSharedPtr<SSearchBox> GraphSearchBox;
	// Opt-in toggle so a query like "BR" doesn't accidentally pick up every
	// asset tagged BR_CORE when the user actually meant the filename.
	TSharedPtr<SCheckBox> SearchIncludeTagsCheckBox;
	TSharedPtr<SComboBox<TSharedPtr<FString>>> GraphViewModeComboBox;
	TArray<TSharedPtr<FString>> GraphViewModeOptions;
	// Which container variant dependencies follow when a chunk exists in both a
	// .utoc and its .uondemandtoc twin. Tie-breaker only.
	TArray<TSharedPtr<FString>> ContainerVariantOptions;
	EContainerVariantPreference ContainerVariantPreference = EContainerVariantPreference::Utoc;

	// Loader — owns all data and loading/export operations
	TSharedPtr<FIoStoreLoader> Loader;

	// UI-owned filtered views + selection state (widget's responsibility)
	TArray<TSharedPtr<FIoStoreAssetInfo>> FilteredAssets;
	TArray<TSharedPtr<FAssetDependency>> CurrentHardDependencies;
	TArray<TSharedPtr<FAssetDependency>> CurrentSoftDependencies;
	TArray<TSharedPtr<FAssetDependency>> CurrentReferencers;
	TSharedPtr<FIoStoreAssetInfo> CurrentSelectedAsset;

	// Navigation history for back/forward
	TArray<TSharedPtr<FIoStoreAssetInfo>> NavigationHistory;
	int32 NavigationHistoryIndex = -1;
	bool bIsNavigating = false;  // Prevent adding to history during navigation

	// Search state
	FString CurrentSearchText;
	int32 SearchMode = 0; // 0=Name, 1=ChunkId, 2=Tags
	bool bSearchIncludeTags = false;

	// Search debounce + async filter — the sweep iterates millions of assets on a large build,
	// so we (a) debounce keystrokes and (b) run the
	// sweep on a worker so the game thread stays responsive while it churns.
	// Each new keystroke pushes the fire time out and cancels any in-flight
	// worker; only the latest-epoch result is committed to FilteredAssets.
	struct FSearchFilterResult
	{
		TArray<TSharedPtr<FIoStoreAssetInfo>> Filtered;
		uint64 Epoch = 0;
	};

	double SearchDebounceFireTime = 0.0;
	// Set true on each keystroke, cleared once the worker launches. Gates the
	// debounce tick so that draining a worker's result doesn't re-arm an
	// indefinite relaunch loop (the tick stops when both flag and worker are
	// idle; the next keystroke re-arms).
	bool bSearchLaunchPending = false;
	uint64 SearchRequestEpoch = 0;
	TSharedPtr<std::atomic<bool>> SearchCancelFlag;
	TPolledTaskSlot<FSearchFilterResult> SearchFilter;

	/**
	 * Something that has to be polled on the game thread until it finishes.
	 *
	 * @return true while it still needs ticking; false when it is idle.
	 */
	using FPumpConsumer = TFunction<bool()>;

	/**
	 * One timer drives every polled consumer in this widget.
	 *
	 * Standalone Slate apps do not pump the game thread's task queue, so a worker cannot marshal
	 * its own completion and everything asynchronous has to be collected by polling. A timer per
	 * feature meant the same start/stop bookkeeping repeated per feature, each able to stand down
	 * while work was still outstanding.
	 */
	void AddPumpConsumer(FPumpConsumer Consumer);

	/** Starts the pump if no consumer has started it already. Cheap to call repeatedly. */
	void EnsurePumpRunning();

	EActiveTimerReturnType PumpTick(double InCurrentTime, float InDeltaTime);

	TArray<FPumpConsumer> PumpConsumers;
	bool bPumpRunning = false;

	/** @return true while a search worker is in flight or a debounced launch is still pending. */
	bool TickSearchDebounce();
	void LaunchAsyncSearchFilter();
	void DrainSearchPendingResult();
	void ApplyFilteredResultDisplay();

	/**
	 * Container asset export, handed back through a polled slot for the same reason as the search
	 * filter: this app does not pump the game thread's task queue.
	 */
	struct FContainerExportResult
	{
		FString Container;
		FString OutputPath;
		bool bSucceeded = false;
	};

	TPolledTaskSlot<FContainerExportResult> ContainerExport;

	/** Result of the last finished container export, for the script runner's exit code. */
	TOptional<bool> LastContainerExportSucceeded;


	/** Asks for a destination, then hands off to StartContainerAssetExport. */
	void ExportContainerAssets(FString Container, EContainerJustificationDirection Direction);
	void DrainContainerExportResult();

public:
	/**
	 * Collects and writes off the game thread, with the destination already chosen.
	 *
	 * Separate from ExportContainerAssets so a script can drive the same path: the file dialog is
	 * modal and would hang an unattended run.
	 *
	 * @return false if an export is already running, which is refused rather than queued.
	 */
	bool StartContainerAssetExport(const FString& Container,
		EContainerJustificationDirection Direction, const FString& OutputPath);

private:

	/**
	 * Drains the export slot.
	 *
	 * Its own timer rather than the search debounce tick: that one is only registered while a
	 * search is pending and stands down when idle, so an export finishing in a quiet window would
	 * never be picked up.
	 */

	/**
	 * Repaint the All Assets filter highlight from the current FilteredAssets.
	 *
	 * Every path that reassigns FilteredAssets has to call this, not just the async one: the
	 * synchronous paths through UpdateAssetList (match-tags toggle, search-mode change, scripted
	 * SelectAsset) otherwise leave the previous filter's nodes lit.
	 */
	void RefreshFilterHighlight();

	// Graph view mode -- the enum lives in ViewerPresentation.h, shared with the presentation
	// decisions that switch on it.
	using EGraphViewMode = IoStoreViewer::EGraphViewMode;
	EGraphViewMode CurrentGraphViewMode = EGraphViewMode::SelectedAssetDependencies;

	// Tree depth
	/**
	 * Bumped by every BuildDependencyGraph call, and reported in ExportViewStateToJson.
	 * Node counts cannot tell a rebuild from a no-op when the rebuild produces the same
	 * graph -- which is the normal case on a build with only one container variant -- so a
	 * scripted test needs this to assert that the refresh decision fired.
	 */
	int32 GraphBuildCount = 0;

	int32 CurrentTreeDepth = 1;
	int32 CurrentReferencerDepth = 0;

	// Slate progress dialog for async load (lives in widget — observes loader via PollProgress)
	TSharedPtr<FContainerLoadingProgress> ActiveProgressDialog;
	FString PendingExportPath;

	// Set when a progress-polling active timer is registered (so we don't register twice)

	// Automation mode: auto-close progress dialogs on load completion (set by FIoStoreScriptRunner)
	bool bAutoCloseProgressDialogs = false;

	static constexpr int32 MaxTreeDepth = 10;
};
