// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "HAL/Platform.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/Attribute.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class ILoreSourceControlBranchExplorerController;
class ILoreSourceControlBranchExplorerRevisionDetailsController;
class SBox;
class SLoreBranchExplorerRevisionDetailsListView;
class SSearchBox;
enum class ELoreBranchExplorerFileState : uint8;
enum class ELoreBranchExplorerLayout : uint8;
struct FKeyEvent;
struct FLoreBranchExplorerRevisionData;
struct FLoreBranchExplorerRevisionDetailsEntry;
struct FLoreBranchExplorerRevisionFileData;

DECLARE_DELEGATE_TwoParams(FOnShowRevisionInOtherView, const FString& /*InBranchId*/, const FString& /*InRevisionId*/);
DECLARE_DELEGATE_TwoParams(FOnFollowRevisionLink, const FString& /*InBranchId*/, const FString& /*InRevisionId*/);

/** Details of the revision selected in the branch explorer, with the files it changed */
class SLoreSourceControlBranchExplorerRevisionDetails : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SLoreSourceControlBranchExplorerRevisionDetails) {}
		SLATE_ARGUMENT(TSharedPtr<ILoreSourceControlBranchExplorerController>, Controller)
		/** The layout of the Branch Explorer holding the panel */
		SLATE_ATTRIBUTE(ELoreBranchExplorerLayout, Layout)
		/** Shows the given revision on the opposite view */
		SLATE_EVENT(FOnShowRevisionInOtherView, OnShowRevisionInOtherView)
		/** Shows the given revision, from the given branch, in the current view; Back then returns to the revision shown before */
		SLATE_EVENT(FOnFollowRevisionLink, OnFollowRevisionLink)
		/** Names the revision Back returns to; empty hides Back */
		SLATE_ATTRIBUTE(FText, BackToolTip)
		SLATE_EVENT(FSimpleDelegate, OnGoBack)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SLoreSourceControlBranchExplorerRevisionDetails() override;

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** Requests the selected revision's details again once the panel is visible */
	void RefreshDetails();

private:
	/** Panel name, with Back once a revision link was followed */
	TSharedRef<SWidget> MakeHeader();
	/** Branch and number of the shown revision with its actions, kept above the scrolled details */
	TSharedRef<SWidget> MakeTitle();
	/** Author, date and description of the shown revision */
	TSharedRef<SWidget> MakeSummary();
	/** Links the parent branch when the shown revision is the branch point of the branch it is shown from */
	TSharedRef<SWidget> MakeBranchedFrom();
	/** Number of modified, deleted and added files shown */
	TSharedRef<SWidget> MakeChangeCounts();
	/** State filter and name search over the file list */
	TSharedRef<SWidget> MakeAssetToolbar();
	TSharedRef<SWidget> MakeStateFilterMenu();
	TSharedRef<SWidget> MakeAssetColumnsHeader();
	TSharedRef<ITableRow> OnGenerateListRow(TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry> InEntry, const TSharedRef<STableViewBase>& InOwnerTable);

	void OnRevisionSelected(const FString& InBranchId, const FString& InRevisionId);
	void OnRevisionDetailsChanged(const FString& InRevisionId);
	/** Shows what is cached of the selected revision */
	void UpdateDetailsView();
	/** Lists the files that pass the search and the state filter, and counts them */
	void UpdateShownFiles();

	void OnSearchTextChanged(const FText& InText);
	FReply OnSearchKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent);
	bool IsStateShown(ELoreBranchExplorerFileState InState) const;
	void ToggleStateShown(ELoreBranchExplorerFileState InState);
	void ResetStateFilter();
	/** Clears the search and shows every state again */
	void ResetAssetFilters();

	bool IsLoadingRevision() const;
	bool IsLoadingFiles() const;
	/** Whether the shown revision is the one the project is synced to */
	bool IsSyncedRevision() const;
	/** Whether the shown revision belongs to a branch the project can be synced to */
	bool IsSyncableBranch() const;
	EVisibility GetSyncButtonVisibility() const;
	/** Takes the place of the sync button on the synced revision while rewound */
	EVisibility GetRestoreAsLatestButtonVisibility() const;
	/** Revision actions only show while the panel is hovered */
	EVisibility GetHoverActionVisibility() const;
	/** The given count, or a dash until the files are listed */
	FText GetCountText(int32 InCount) const;

	TSharedPtr<ILoreSourceControlBranchExplorerController> Controller;
	TSharedPtr<ILoreSourceControlBranchExplorerRevisionDetailsController> DetailsController;
	TAttribute<ELoreBranchExplorerLayout> Layout;
	FOnShowRevisionInOtherView OnShowRevisionInOtherViewDelegate;
	FOnFollowRevisionLink OnFollowRevisionLinkDelegate;
	TAttribute<FText> BackToolTip;
	FSimpleDelegate OnGoBackDelegate;

	/** The branch the selected revision is shown from, whose cache holds it */
	FString BranchId;
	/** The selected revision, empty for none */
	FString RevisionId;
	/** The revision shown, null until fetched */
	TSharedPtr<FLoreBranchExplorerRevisionData> Revision;
	/** Set until the details are requested, which waits for the panel to be visible */
	bool bIsDetailsRequestPending = false;

	/** Every file changed by the shown revision */
	TArray<TSharedPtr<FLoreBranchExplorerRevisionFileData>> Files;
	/** One per file, in the same order */
	TArray<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>> FileEntries;
	/** Replaced whenever another revision is shown */
	TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry> DetailsEntry;
	TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry> FilesStatusEntry;
	/** The details, then the files that pass the search and the state filter, or the files status; must be kept alive for SListView */
	TArray<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>> ListEntries;
	int32 NumModified = 0;
	int32 NumRemoved = 0;
	int32 NumAdded = 0;

	/** Matched against the asset names and paths, empty to show all */
	FText SearchText;
	/** States unchecked in the filter menu, empty to show all */
	TSet<ELoreBranchExplorerFileState> HiddenStates;

	TSharedPtr<SBox> TitleBox;
	/** Lives in the details entry, so it is rebuilt along with it */
	TSharedPtr<SSearchBox> SearchBox;
	TSharedPtr<SLoreBranchExplorerRevisionDetailsListView> ListView;
};
