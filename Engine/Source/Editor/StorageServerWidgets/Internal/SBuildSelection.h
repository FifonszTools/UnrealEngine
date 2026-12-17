// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BuildSelectionInternal.h"
#include "Experimental/BuildServerInterface.h"
#include "Framework/Text/SlateHyperlinkRun.h"
#include "Experimental/ZenServerInterface.h"
#include "Internationalization/Regex.h"
#include "HAL/CriticalSection.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWidget.h"
#include "Widgets/Views/ITableRow.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Views/STableViewBase.h"

#define UE_API STORAGESERVERWIDGETS_API

class FUProjectDictionary;
class SBuildArtifactSelection;
class SMultiSelectComboBox;

namespace UE::Zen::Build
{
	struct FBuildReference;
}

DECLARE_DELEGATE_OneParam(FPreBuildTransfer, UE::Zen::Build::EBuildTransferRequestFlags& /*RequestFlags*/);

DECLARE_DELEGATE_OneParam(FPreOplogBuildTransfer, UE::Zen::Build::EBuildTransferRequestFlags& /*RequestFlags*/);

DECLARE_DELEGATE_FourParams(FOnBuildTransferStarted, UE::Zen::Build::FBuildServiceInstance::FBuildTransfer /*Transfer*/,
	FStringView /*Name*/,
	FStringView /*Platform*/,
	FStringView /*CommitIdentifier*/);

class SBuildSelection : public SCompoundWidget
{
	SLATE_BEGIN_ARGS(SBuildSelection)
		: _ZenServiceInstance(nullptr)
		, _BuildServiceInstance(nullptr)
	{ }

	SLATE_ATTRIBUTE(TSharedPtr<UE::Zen::FZenServiceInstance>, ZenServiceInstance);
	SLATE_ATTRIBUTE(TSharedPtr<UE::Zen::Build::FBuildServiceInstance>, BuildServiceInstance);

	SLATE_EVENT(FPreBuildTransfer, PreBuildTransfer)
	SLATE_EVENT(FPreOplogBuildTransfer, PreOplogBuildTransfer)
	SLATE_EVENT(FOnBuildTransferStarted, OnBuildTransferStarted)

	// Optional Slate rich-text markup shown beneath the build list when a
	// namespace/bucket refresh or build-list retrieval fails. May contain an
	// <a id="browser" href="...">...</> hyperlink to a support channel. Empty
	// disables the support line entirely.
	SLATE_ARGUMENT(FText, FailureSupportMessage)
	SLATE_END_ARGS()

	struct FBuildGroup : public TSharedFromThis<FBuildGroup>
	{
		FString Namespace;
		FString DisplayName;
		FString CommitIdentifier;
		FDateTime CreatedAt;
		FString Category;
		FString Job;
		TMap<FString, UE::BuildSelection::Internal::FArtifact> NamedArtifacts;
		bool bIsPreflight;
	};

	UE_API SBuildSelection();
	UE_API virtual ~SBuildSelection();

	UE_API void Construct(const FArguments& InArgs);

	enum class EBuildArtifactAction
	{
		None,
		Highlight,
		HighlightAndDownload
	};
	UE_API void ActOnBuildArtifact(EBuildArtifactAction Action, const UE::Zen::Build::FBuildReference& BuildReference, bool bRebuildLists = true);

	/**
	 * Hosts that show this widget alongside another view (e.g. behind a widget switcher) mark it
	 * inactive while hidden. An inactive widget does not query the build service; list rebuilds
	 * are deferred until it is activated again. Widgets are active by default.
	 */
	UE_API void SetActive(bool bInActive);

	/**
	 * Trigger a fresh fetch of the build server's namespaces and buckets. The
	 * fetch is asynchronous; the build group / build lists rebuild themselves
	 * via the existing OnRefreshNamespacesAndBucketsComplete subscription set
	 * up in Construct(). Safe to call from the game thread.
	 *
	 * If OnComplete is provided, it is invoked when the asynchronous refresh
	 * finishes (on the build service's notification thread — marshal back to
	 * the game thread inside the callback if needed). When no build service
	 * is attached, OnComplete is invoked synchronously so callers don't get
	 * stuck waiting.
	 */
	UE_API void Refresh(TUniqueFunction<void()> OnComplete = {});

	/**
	 * Returns true while either the initial population of namespaces / buckets
	 * has not yet completed, or while a user-instigated Refresh() is in flight.
	 * Returns false when the initial population cannot run because the build
	 * service connection failed (see HasConnectionFailure()), so that refresh-style
	 * actions become available to retry. Safe to call from any thread.
	 * Callers gating UI on this should disable refresh-style actions while it
	 * returns true.
	 */
	UE_API bool IsRefreshing() const;
private:
	enum class EBuildType
	{
		Oplog,
		StagedBuild,
		PackagedBuild,
		EditorPreCompiledBinary,
		EditorInstalledBuild,
		Unknown,
		Count
	};
	struct FKnownBuildType
	{
		EBuildType Type;
		FText UserText;
		int DefaultSelectionOrdering;
	};
	static TPair<FRegexPattern, FKnownBuildType> MakeKnownBuildTypePattern(const FStringView InPattern, EBuildType Type, FText&& InText, int InDefaultSelectionOrdering = 0);
	EBuildType GetSelectedBuildType() const;
	void RebuildLists();
	void RegenerateBuildGroups(TArrayView<UE::BuildSelection::Internal::FBuildStateWithStatus> QueryStates);
	void RefreshPresentedBuildGroups();
	void RegenerateActivePlatformFilters();
	void ValidateBuildGroupSelection();
	TSharedRef<SWidget> OnGenerateTextBlockFromString(TSharedPtr<FString> Item);
	TSharedRef<SWidget> OnGenerateBuildTypeTextBlockFromString(TSharedPtr<FString> Item);
	bool DoesPassAllViewFilters(TSharedPtr<FBuildGroup> InItem) const;
	void PostViewFilterChange();
	bool BuildGroupIsSelectableOrNavigable(TSharedPtr<FBuildGroup> InItem) const;
	TSharedRef<ITableRow> GenerateBuildGroupRow(TSharedPtr<FBuildGroup> InItem, const TSharedRef<STableViewBase>& InOwningTable);
	TSharedPtr<SWidget> OnGetBuildGroupContextMenuContent() const;
	void OnChooseDestinationDirectoryClicked();
	void OnChooseTransferFilterClicked();
	TSharedRef<SWidget> GetBuildDestinationPanel();
	TSharedRef<SWidget> MakeDestinationEditableComboBox();
	TSharedRef<SWidget> GetGridPanel();
	void RefreshArtifactSelectionWidget(TSharedPtr<FBuildGroup> Item);
	void BuildGroupSelectionChanged(TSharedPtr<FBuildGroup> Item, ESelectInfo::Type SelectInfo);
	EColumnSortMode::Type GetColumnSortMode(const FName ColumnId) const;
	void OnColumnSortModeChanged(const EColumnSortPriority::Type SortPriority, const FName& ColumnId, const EColumnSortMode::Type InSortMode);
	void EnforceTargetedBuildActionOnGroup();

	FText ConvertBuildTypeToText(const FString& InBuildType);
	int ConvertBuildTypeToDefaultSelectionOrdering(const FString& InBuildType);

	void SetUserSelectedDestination(const FStringView InDestination);
	FString GetUserSelectedDestination() const;
	FString GetDefaultDestination() const;
	FString GetEffectiveDestination() const;
	static FString ComputeDestinationForProjectFile(EBuildType BuildType, const FString& ProjectFilename);

	// Returns (value, path) pairs to present as destination presets in the editable combobox. The
	// path is the associated project root directory in both cases (shown after the value in each row).
	// For oplogs, value is a zenserver project id (the union of ids already on the local zenserver and
	// the potential ids computed for the project in each known root).
	// For non-oplogs, value is the computed download folder for the project in each known root.
	TArray<TPair<FString, FString>> GetOplogDestinationPresets() const;
	TArray<TPair<FString, FString>> GetNonOplogDestinationPresets() const;

	// Scans the known project roots (engine installations + user-selected/fallback dictionary roots)
	// for a .uproject matching the currently selected project and appends a preset per root:
	// value = ComputeDestinationForProjectFile(BuildType, uproject), path = the root.
	// Dedupes by value via SeenValues. For oplogs this yields the potential oplog
	// project ids even when no oplog exists yet.
	void CollectWorkspaceProjectPresets(EBuildType BuildType, TSet<FString>& SeenValues, TArray<TPair<FString, FString>>& OutPresets) const;

	void SetUserSelectedAppendBuildNameToDestination(bool bAppendBuildNameToDestination);
	void SetUserSelectedTransferFilter(const FStringView InIncludeFilter, const FStringView InExcludeFilter);

	void SetSelectedStream(const TSharedPtr<FString> InSelectedStream);
	void SetSelectedProject(const TSharedPtr<FString> InSelectedProject);
	void SetSelectedBuildType(const TSharedPtr<FString> InBuildType);
	void SetIncludePreflights(const bool bInIncludePreflights);

	void SetUserSelectedProjectDictionaryRoot(FStringView InRoot);
	void SetFallbackProjectDictionaryRoot(FStringView InRoot);

	static FString SanitizeForPath(const FString& InString);
	static FString SanitizeForZenId(const FString& InString);
	static FString SanitizeBranch(const FString& InString);
	static FString SanitizeBucket(const FString& InString);

	static const TCHAR* LexToString(EBuildType BuildType);

	// HyperlinkDecorator click handler for the config-driven support message; launches
	// the href URL from the rich-text <a> run's metadata.
	static void OnSupportLinkClicked(const FSlateHyperlinkRun::FMetadata& Metadata);

	// True when the build service connection failed before the initial population could run and
	// no user-instigated Refresh() is in flight. The namespace refresh is only started after a
	// successful connection, so without this the footer would report "Loading..." forever while
	// the login panel says "Not Connected". Reads only atomics and ConnectionStateSource, so it is
	// safe from any thread, which keeps IsRefreshing() safe from any thread too.
	bool HasConnectionFailure() const;

	FReply ExploreDestination_OnClicked();
	void DownloadSelectedArtifactsInSelectedBuildGroup();
	bool DownloadItem(const FBuildGroup& Group, const FString& ArtifactName, const UE::BuildSelection::Internal::FArtifact& Artifact, FString&& DownloadSpecJSONContents = FString(), TArray<FString>&& PartNames = TArray<FString>());

	TMap<FString, FString> EngineInstallations;

	FString FallbackProjectDictionaryRootDir;
	TUniquePtr<FUProjectDictionary> FallbackProjectDictionary;

	FString UserSelectedProjectDictionaryRootDir;
	TUniquePtr<FUProjectDictionary> UserSelectedProjectDictionary;

	FString BranchName;
	// Branch this tool was built from (from Build.version), used as the fallback stream when the
	// saved or requested BranchName is not offered by the build service.
	FString BuiltFromBranch;
	int EffectiveCompatibleChangelist = 0;

	TSharedPtr<SComboBox<TSharedPtr<FString>>> ProjectWidget;
	TSharedPtr<SComboBox<TSharedPtr<FString>>> StreamWidget;
	TSharedPtr<SComboBox<TSharedPtr<FString>>> BuildTypeWidget;
	TSharedPtr<SMultiSelectComboBox> PlatformFiltersWidget;

	TSharedPtr<SBuildArtifactSelection> BuildArtifactSelection;

	TArray<TSharedPtr<FString>> ProjectList;
	TArray<TSharedPtr<FString>> StreamList;
	TArray<TSharedPtr<FString>> BuildTypeList;
	TArray<TSharedPtr<FString>> PlatformList;

	struct FTransferFilter
	{
		FString IncludeFilter;
		FString ExcludeFilter;
	};

	mutable FRWLock TargetedBuildIdLock;
	EBuildArtifactAction TargetedBuildIdAction = EBuildArtifactAction::None;
	FCbObjectId TargetedBuildId;

	TArray<FString> ActivePlatformFilters;
	FString UserSelectedDestinations[(int)EBuildType::Count];
	FTransferFilter UserSelectedTransferFilters[(int)EBuildType::Count];
	bool bAppendBuildNameToDestinations[(int)EBuildType::Count];
	bool bCleanDestinations[(int)EBuildType::Count];

	TSharedPtr<FString> SelectedStream;
	TSharedPtr<FString> SelectedProject;
	TSharedPtr<FString> SelectedBuildType;
	FString SelectedTextFilter;
	bool bIncludePreflights = true;

	TArray<TPair<FRegexPattern, FKnownBuildType>> KnownBuildTypePatterns;

	TSharedPtr<SListView<TSharedPtr<SBuildSelection::FBuildGroup>>> BuildGroupListView;
	FName BuildGroupSortByColumn;
	EColumnSortMode::Type BuildGroupSortMode;

	std::atomic<uint32> BuildListRefreshesInProgress = 0;
	std::atomic<uint32> BuildRefreshGeneration = 0;

	// Flips true the first time OnRefreshNamespacesAndBucketsComplete fires —
	// i.e., once the initial population finishes. Atomic so IsRefreshing() is
	// safe to query from any thread; relaxed ordering is sufficient because
	// the flag isn't gating any data dependencies.
	std::atomic<bool> bHasCompletedInitialRefresh = false;
	// Set true while a Refresh() call is awaiting completion. Cleared from the
	// callback we pass to RefreshNamespacesAndBuckets. Atomic for the same
	// reason as the flag above.
	std::atomic<bool> bUserRefreshInFlight = false;

	// See SetActive(). Only accessed on the game thread.
	bool bIsActive = true;
	bool bListsDirty = false;

	// The service instance whose connection state HasConnectionFailure() reads. Captured once in
	// Construct() rather than re-evaluating the BuildServiceInstance attribute, whose getter is
	// not thread-safe; the instance's own connection state is atomic.
	TWeakPtr<UE::Zen::Build::FBuildServiceInstance> ConnectionStateSource;

	// Current failure messages shown in the build-list footer. Empty when there is
	// no current failure. Written only on the game thread (inside ExecuteOnGameThread
	// blocks of the refresh / list completions) and read only by footer attribute
	// lambdas (also game thread), so plain FText is sufficient — no atomics needed.
	FText NamespacesRefreshFailureMessage;
	FText BuildListFailureMessage;
	// Optional config-driven support message (rich-text markup, may contain a
	// hyperlink). Set once from the FailureSupportMessage Slate arg in Construct.
	FText FailureSupportMessage;

	TArray<TSharedPtr<SBuildSelection::FBuildGroup>> BuildGroups;
	TArray<TSharedPtr<SBuildSelection::FBuildGroup>> PresentedBuildGroups;

	TAttribute<TSharedPtr<UE::Zen::FZenServiceInstance>> ZenServiceInstance;
	TAttribute<TSharedPtr<UE::Zen::Build::FBuildServiceInstance>> BuildServiceInstance;
	FPreBuildTransfer PreBuildTransfer;
	FPreOplogBuildTransfer PreOplogBuildTransfer;
	FOnBuildTransferStarted OnBuildTransferStarted;
};

typedef TSharedPtr<SBuildSelection::FBuildGroup> FBuildSelectionBuildGroupPtr;

class SBuildGroupTableRow : public SMultiColumnTableRow<FBuildSelectionBuildGroupPtr>
{
public:
	SLATE_BEGIN_ARGS(SBuildGroupTableRow) { }
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTableView, const FBuildSelectionBuildGroupPtr InBuildGroup);
	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& ColumnName) override;
	const FSlateBrush* GetBorder() const override;
	FReply OnBrowseClicked();

private:
	FBuildSelectionBuildGroupPtr BuildGroup;
};

#undef UE_API
