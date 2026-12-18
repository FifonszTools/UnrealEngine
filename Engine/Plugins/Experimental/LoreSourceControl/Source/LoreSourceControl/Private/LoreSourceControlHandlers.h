// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "LoreSourceControlSchema.h"

struct FLoreBranchExplorerRevisionData;

namespace LoreSourceControlHandlers
{
	bool CanRevertAllChanges();
	bool RevertAllChanges();

	bool SwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, const FString& InTargetRevisionId = FString());
	bool BackupAndSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, const FString& InTargetRevisionId = FString());
	bool CanSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, bool bConsiderPersonalBranches, FText* OutErrorMessage = nullptr);
	bool CanSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, FText* OutErrorMessage = nullptr);

	/** If merging branch is not given, will validate general cases and not check for same branch, etc. */
	bool CanMergeBranch(const FString& InRepositoryRoot, const FString* InMergingBranch = nullptr, FText* OutErrorMessage = nullptr);
	bool MergeBranch(const FString& InRepositoryRoot, const FString& InMergingBranch);

	bool CanCreateBranch(const FString& InRepositoryRoot, FText* OutErrorMessage = nullptr);
	bool CreateBranch(const FString& InRepositoryRoot, const FString& InBranchName, const FString& InParentBranchId);

	bool CanArchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId, FText* OutErrorMessage = nullptr);
	bool ArchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId);

	bool CanUnarchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId, FText* OutErrorMessage = nullptr);
	bool UnarchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId);

	/** Blocked while the active editor modes don't allow auto-saving, as the world reload could lose their work in progress */
	bool CanSyncLatest();
	/** Syncs every project to its latest revision once the user decides what happens to the changes made while any of them is rewound; returns false when cancelled or failed */
	bool SyncLatest();
	/** Like SyncLatest, for a known latest revision of InRepositoryRoot; only that repository's changes count as made while rewound */
	bool SyncToLatestRevision(const FString& InRepositoryRoot, const FString& InLatestRevisionId);
	/** Brings the Branch History panel back into focus after the world reload, when it had it */
	bool SyncToRevision(const FString& InRevisionId);

	/** Blocked while the active editor modes don't allow auto-saving, as the world reload could lose their work in progress */
	bool CanCheckInChanges();
	/** Opens the check-in dialog, restoring the archived local branches first once the user agrees; ignored while that dialog is open */
	void CheckInChanges();

	/** Blocked while the active editor modes don't allow auto-saving */
	bool CanRestoreAsLatest();
	/** Promotes the revision the repository's local branch is synced to as its latest, once the user confirms and describes it; returns false when cancelled or failed */
	bool RestoreAsLatest(const FString& InRepositoryRoot);

	void DisplaySourceControlOperationNotification(const FText& Message, SNotificationItem::ECompletionState CompletionState);

	bool CanBackupLocalChanges();
	bool BackupLocalChanges(bool bInInteractive);
}

/** Matches the button order of the Changes Made While Rewound dialog */
enum class EChangesMadeWhileRewoundChoice : int32
{
	BringChanges = 0,
	Revert = 1,
	Cancel = 2,
};

namespace LoreSourceControlDialogs
{
	/** Asks whether to bring the changes made while rewound forward or revert them before syncing; cancels when the user can't be prompted */
	EChangesMadeWhileRewoundChoice ShowChangesMadeWhileRewoundDialog(TConstArrayView<FString> InRewoundRepositoryRoots);

	/** A zero InRevisionNumber means the latest revision, without naming its version */
	void ShowNotCompatibleDialog(uint64 InRevisionNumber, const FString& InRevisionCompatibilityVersion);

	/** Asks to restore the archived local branches, given as repository root and branch id, before checking in; true when the user can't be prompted */
	bool ShowUnarchiveOnCheckInDialog(TConstArrayView<TPair<FString, FString>> InBranchesToUnarchive);

	/** Asks to restore the archived local branch of InRepositoryRoot before Restore as Latest; true when the user can't be prompted */
	bool ShowUnarchiveOnRestoreAsLatestDialog(const FString& InRepositoryRoot);

	/** Lists the revisions Restore as Latest skips and asks for its description; returns false when the user cancels, otherwise the description they confirmed */
	bool ShowRestoreAsLatestDialog(uint64 InSyncedNumber, const TArray<TSharedPtr<FLoreBranchExplorerRevisionData>>& InRevisionsToSkip, FString& OutDescription);
}
